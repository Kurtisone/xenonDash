/**
 * @file        core/threading_posix.cpp
 * @brief       POSIX platform threading implementations
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 * @license     BSD 3-Clause License
 */

#include <runtime/platform.h>
#include <runtime/thread.h>

static_assert(RT_PLATFORM_LINUX || RT_PLATFORM_MAC, "This file is POSIX-only");

#include <signal.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <cerrno>
#include <cstddef>
#include <ctime>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

#include <pthread.h>
#include <semaphore.h>
#include <sys/mman.h>

#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include <runtime/assert.h>
#include <runtime/chrono/chrono_steady_cast.h>
#include <runtime/logging.h>
#include <runtime/thread/timer_queue.h>
#include <runtime/types.h>

#include <sched.h>


// SIGEV_THREAD_ID in timer_create(...) is a Linux extension
#define RT_HAS_SIGEV_THREAD_ID 1
#ifdef __GLIBC__
#define sigev_notify_thread_id _sigev_un._tid
#endif
#if __GLIBC__ == 2 && __GLIBC_MINOR__ < 30
#define gettid() syscall(SYS_gettid)
#endif

namespace runtime::thread {


template <typename _Rep, typename _Period>
inline timespec DurationToTimeSpec(std::chrono::duration<_Rep, _Period> duration) {
  auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(duration);
  auto div = ldiv(nanoseconds.count(), 1000000000L);
  return timespec{div.quot, div.rem};
}

// Thread interruption is done using user-defined signals
// This implementation uses the SIGRTMAX - SIGRTMIN to signal to a thread
// gdb tip, for SIG = SIGRTMIN + SignalType : handle SIG nostop
// lldb tip, for SIG = SIGRTMIN + SignalType : process handle SIG -s false
enum class SignalType {
  kThreadSuspend,
  k_Count
};

int GetSystemSignal(SignalType num) {
  auto result = SIGRTMIN + static_cast<int>(num);
  assert_true(result < SIGRTMAX);
  return result;
}

SignalType GetSystemSignalType(int num) {
  return static_cast<SignalType>(num - SIGRTMIN);
}

std::array<std::atomic<bool>, static_cast<size_t>(SignalType::k_Count)> signal_handler_installed =
    {};

static void signal_handler(int signal, siginfo_t* info, void* context);

void install_signal_handler(SignalType type) {
  bool expected = false;
  if (!signal_handler_installed[static_cast<size_t>(type)].compare_exchange_strong(expected,
                                                                                   true)) {
    return;
  }
  struct sigaction action{};
  action.sa_flags = SA_SIGINFO | SA_RESTART;
  action.sa_sigaction = signal_handler;
  sigemptyset(&action.sa_mask);
  if (sigaction(GetSystemSignal(type), &action, nullptr) != 0) {
    signal_handler_installed[static_cast<size_t>(type)] = false;
  }
}

// TODO(dougvj)
void EnableAffinityConfiguration() {}

// uint64_t ticks() { return mach_absolute_time(); }

uint32_t current_thread_system_id() {
  return static_cast<uint32_t>(syscall(SYS_gettid));
}

void MaybeYield() {
  sched_yield();
  __sync_synchronize();
}

void SyncMemory() {
  __sync_synchronize();
}

void Sleep(std::chrono::microseconds duration) {
  timespec rqtp = DurationToTimeSpec(duration);
  timespec rmtp = {};
  auto p_rqtp = &rqtp;
  auto p_rmtp = &rmtp;
  int ret = 0;
  do {
    ret = nanosleep(p_rqtp, p_rmtp);
    // Swap requested for remaining in case of signal interruption
    // in which case, we start sleeping again for the remainder
    std::swap(p_rqtp, p_rmtp);
  } while (ret == -1 && errno == EINTR);
}

// TODO(bwrsandman) Implement by allowing alert interrupts from IO operations
thread_local bool alertable_state_ = false;
thread_local bool interruptible_ = false;

TlsHandle AllocateTlsHandle() {
  auto key = static_cast<pthread_key_t>(-1);
  auto res = pthread_key_create(&key, nullptr);
  assert_zero(res);
  assert_true(key != static_cast<pthread_key_t>(-1));
  return static_cast<TlsHandle>(key);
}

bool FreeTlsHandle(TlsHandle handle) {
  return pthread_key_delete(static_cast<pthread_key_t>(handle)) == 0;
}

uintptr_t GetTlsValue(TlsHandle handle) {
  return reinterpret_cast<uintptr_t>(pthread_getspecific(static_cast<pthread_key_t>(handle)));
}

bool SetTlsValue(TlsHandle handle, uintptr_t value) {
  return pthread_setspecific(static_cast<pthread_key_t>(handle), reinterpret_cast<void*>(value)) ==
         0;
}


using WaitDeadline = std::chrono::steady_clock::time_point;
constexpr WaitDeadline kNoDeadline = WaitDeadline::max();

WaitDeadline DeadlineFromTimeout(std::chrono::milliseconds timeout) {
  // Au-delà d'un siècle : sans délai (la somme déborderait des nanosecondes de l'horloge).
  if (timeout >= std::chrono::hours(24 * 365 * 100)) return kNoDeadline;
  return std::chrono::steady_clock::now() + timeout;
}

// Verrou robuste : reste utilisable si son propriétaire est arrêté en le tenant (Thread::Terminate).
class RobustMutex {
 public:
  RobustMutex() {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_init(&mutex_, &attr);
    pthread_mutexattr_destroy(&attr);
  }
  ~RobustMutex() { pthread_mutex_destroy(&mutex_); }
  RobustMutex(const RobustMutex&) = delete;
  RobustMutex& operator=(const RobustMutex&) = delete;

  void lock() {
    if (pthread_mutex_lock(&mutex_) == EOWNERDEAD) pthread_mutex_consistent(&mutex_);
  }
  void unlock() { pthread_mutex_unlock(&mutex_); }
  pthread_mutex_t* native_handle() { return &mutex_; }

 private:
  pthread_mutex_t mutex_;
};

// Réveil d'une attente en cours : un sémaphore par attente, posté par chaque objet où elle est inscrite.
class Waker {
 public:
  Waker() { sem_init(&semaphore_, 0, 0); }
  ~Waker() { sem_destroy(&semaphore_); }
  Waker(const Waker&) = delete;
  Waker& operator=(const Waker&) = delete;

  // Verrou de l'objet inscrit tenu : l'attente ne peut pas se désinscrire (et détruire ce sémaphore) pendant l'appel.
  void Wake() {
    if (!woken_.exchange(true, std::memory_order_acq_rel)) sem_post(&semaphore_);
  }

  // Faux si l'échéance est passée. Seul point d'annulation d'une attente (Thread::Terminate).
  bool Sleep(WaitDeadline deadline) {
    int result;
    if (deadline == kNoDeadline) {
      result = sem_wait(&semaphore_);
    } else {
      const timespec until = DurationToTimeSpec(deadline.time_since_epoch());
      result = sem_clockwait(&semaphore_, CLOCK_MONOTONIC, &until);
    }
    if (result != 0) return errno != ETIMEDOUT;  // EINTR : retester
    woken_.exchange(false, std::memory_order_acq_rel);  // avant de retester les objets
    return true;
  }

 private:
  sem_t semaphore_;
  std::atomic<bool> woken_{false};
};

// Rappels en file d'un fil (APC) : une attente alertable s'y inscrit pour être réveillée par le suivant.
struct AlertSource {
  std::mutex mutex;
  std::atomic<bool> pending{false};
  Waker* waker = nullptr;  // protégé par mutex
};

class PosixConditionBase {
 public:
  using Objects = std::span<PosixConditionBase* const>;

  virtual ~PosixConditionBase() = default;
  virtual bool Signal() = 0;

  // Attend un des `handles` (ou tous), jusqu'à `deadline`. Rend l'indice du premier signalé.
  //
  // Aucun sondage : le fil s'inscrit sur chaque objet, puis dort jusqu'à ce que l'un d'eux (ou un rappel de `alert`,
  // rendu kUserCallback) le réveille. `to_signal` est signalé une fois l'attente inscrite : un fil qu'il débloque et qui
  // signale aussitôt l'objet attendu ne peut plus reprendre ce signal (SignalObjectAndWait ; le code invité y compte
  // pour ses poignées de main). De même un Set suivi d'un Reset pendant l'attente la satisfait (amont a7cae756).
  static std::pair<WaitResult, size_t> WaitUntil(Objects handles, bool wait_all, WaitDeadline deadline,
                                                 AlertSource* alert, PosixConditionBase* to_signal,
                                                 AlertSource* interrupt = nullptr) {
    // Un même objet peut figurer deux fois (deux handles du même événement) : verrou, inscription et consommation ne se
    // font qu'une fois par objet. Verrous pris par adresse croissante : deux attentes croisées ne se bloquent pas.
    std::vector<PosixConditionBase*> sorted;
    Objects objects = handles;
    if (handles.size() > 1) {
      sorted.assign(handles.begin(), handles.end());
      std::sort(sorted.begin(), sorted.end(), std::less<>());
      sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
      objects = sorted;
    }

    // Annulation différée : un fil arrêté pendant l'attente l'est dans Waker::Sleep, où ~Registration le désinscrit.
    int cancel_type = PTHREAD_CANCEL_DEFERRED;
    pthread_setcanceltype(PTHREAD_CANCEL_DEFERRED, &cancel_type);
    auto result = WaitRegistered(handles, objects, wait_all, deadline, alert, to_signal, interrupt);
    pthread_setcanceltype(cancel_type, nullptr);
    return result;
  }

  virtual void* native_handle() const { return const_cast<RobustMutex&>(mutex_).native_handle(); }

 protected:
  inline virtual bool signaled() const = 0;
  inline virtual void post_execution() = 0;
  // Called with mutex_ held when a thread enters/leaves a wait on this object.
  virtual void OnWaitEnter() {}
  virtual void OnWaitExit() {}
  // Objet pris par une attente (verrou tenu) : vrai une fois s'il avait été abandonné par un fil fini.
  virtual bool TakeAbandoned() { return false; }
  // Après une attente satisfaite, sans aucun verrou.
  virtual void AfterWait() {}

  // À appeler, mutex_ tenu, après tout changement qui peut satisfaire une attente : rien ne sonde l'état.
  void WakeWaiters() {
    for (auto* waker : wakers_) waker->Wake();
  }

  RobustMutex mutex_;

 private:
  static void LockAll(Objects objects) {
    for (auto* o : objects) o->mutex_.lock();
  }
  static void UnlockAll(Objects objects) {
    for (auto* o : objects) o->mutex_.unlock();
  }

  // Inscription d'une attente sur ses objets et sur les rappels du fil ; retirée aussi si le fil est arrêté.
  class Registration {
   public:
    // Verrous des objets tenus.
    Registration(Objects objects, AlertSource* alert, AlertSource* interrupt)
        : objects_(objects), alert_(alert), interrupt_(interrupt) {
      for (auto* o : objects_) {
        o->OnWaitEnter();
        o->wakers_.push_back(&waker_);
      }
      for (auto* source : {alert_, interrupt_}) {
        if (!source) continue;
        std::lock_guard lock(source->mutex);
        source->waker = &waker_;
      }
    }
    ~Registration() {
      for (auto* source : {alert_, interrupt_}) {
        if (!source) continue;
        std::lock_guard lock(source->mutex);
        source->waker = nullptr;
      }
      if (!left_) {
        LockAll(objects_);
        Leave();
        UnlockAll(objects_);
      }
    }
    // Verrous des objets tenus.
    void Leave() {
      left_ = true;
      for (auto* o : objects_) {
        std::erase(o->wakers_, &waker_);
        o->OnWaitExit();
      }
    }
    Waker& waker() { return waker_; }

   private:
    Objects objects_;
    AlertSource* alert_;
    AlertSource* interrupt_;
    Waker waker_;
    bool left_ = false;
  };

  static std::pair<WaitResult, size_t> WaitRegistered(Objects handles, Objects objects, bool wait_all,
                                                      WaitDeadline deadline, AlertSource* alert,
                                                      PosixConditionBase* to_signal, AlertSource* interrupt) {
    LockAll(objects);
    Registration registration(objects, alert, interrupt);
    if (to_signal) {
      UnlockAll(objects);
      if (!to_signal->Signal()) return {WaitResult::kFailed, 0};
      LockAll(objects);
    }

    bool expired = deadline != kNoDeadline && std::chrono::steady_clock::now() >= deadline;
    while (true) {
      // Tested before the objects: a stopping thread must not consume a signal.
      if (interrupt && interrupt->pending.load(std::memory_order_acquire)) {
        UnlockAll(objects);
        return {WaitResult::kInterrupted, 0};
      }
      const auto is_signaled = [](const PosixConditionBase* h) { return h->signaled(); };
      size_t index = 0;
      bool satisfied;
      if (wait_all) {
        satisfied = !handles.empty() && std::all_of(handles.begin(), handles.end(), is_signaled);
      } else {
        index = std::find_if(handles.begin(), handles.end(), is_signaled) - handles.begin();
        satisfied = index < handles.size();
      }
      if (satisfied) {
        const Objects taken = wait_all ? objects : handles.subspan(index, 1);
        bool abandoned = false;
        for (auto* o : taken) {
          o->post_execution();
          abandoned |= o->TakeAbandoned();
        }
        registration.Leave();
        UnlockAll(objects);
        for (auto* o : taken) o->AfterWait();
        return {abandoned ? WaitResult::kAbandoned : WaitResult::kSuccess, index};
      }
      UnlockAll(objects);

      if (alert && alert->pending.load(std::memory_order_acquire)) return {WaitResult::kUserCallback, 0};
      if (expired) return {WaitResult::kTimeout, 0};
      expired = !registration.waker().Sleep(deadline);
      LockAll(objects);
    }
  }

  std::vector<Waker*> wakers_;  // attentes en cours, protégé par mutex_
};

// There really is no native POSIX handle for a single wait/signal construct
// pthreads is at a lower level with more handles for such a mechanism.
// This simple wrapper class functions as our handle; waits and signals are in
// PosixConditionBase.
template <typename T>
class PosixCondition {};

template <>
class PosixCondition<Event> : public PosixConditionBase {
 public:
  PosixCondition(bool manual_reset, bool initial_state)
      : signal_(initial_state), manual_reset_(manual_reset) {}
  virtual ~PosixCondition() = default;

  bool Signal() override {
    Set();
    return true;
  }

  // Signale l'événement ; rend vrai s'il l'était avant l'appel (amont e2d2bee9 : KeSetEvent rend l'état précédent).
  bool Set() {
    auto lock = std::unique_lock(mutex_);
    const bool was_signaled = raised();
    if (manual_reset_) {
      // On Windows and the 360 kernel, SetEvent satisfies every wait that is
      // in progress at that moment; a ResetEvent right after (the Set/Reset
      // "pulse" that guest condition variables rely on) only affects threads
      // that start waiting later. Remember the ticket boundary so the threads
      // already waiting still return success after the reset.
      mark(true);
      release_boundary_ = next_ticket_;
      WakeWaiters();
      return was_signaled;
    }
    // Auto-reset: on Windows, SetEvent with a waiting thread hands the signal
    // to that thread inside the kernel, so a thread that starts waiting
    // afterwards can never take it. Emulate that by reserving one release for
    // the threads already waiting (tickets below the boundary); only when no
    // such thread exists does the event stay plainly signaled.
    if (waiters_ > release_count_) {
      if (release_count_ == 0) {
        release_boundary_ = next_ticket_;
        eligible_waiters_ = waiters_;
      }
      ++release_count_;
    } else {
      mark(true);
    }
    WakeWaiters();
    return was_signaled;
  }

  bool Reset() {
    auto lock = std::unique_lock(mutex_);
    const bool was_signaled = raised();
    mark(false);
    return was_signaled;
  }

  void ShareGuestSignal(std::atomic<uint32_t>* word) {
    auto lock = std::unique_lock(mutex_);
    guest_word_ = word;
    mark(signal_);
  }

 private:
  // Etat signalé : le jeu l'efface aussi en écrivant 0 dans l'en-tête invité (KeResetEvent en ligne du XDK), sans nous
  // appeler. Un signal ainsi effacé ne doit plus satisfaire d'attente.
  bool raised() const {
    return signal_ && (!guest_word_ || guest_word_->load(std::memory_order_acquire) != 0);
  }
  void mark(bool state) {
    signal_ = state;
    if (guest_word_) {
      guest_word_->store(state ? runtime::byte_swap(uint32_t(1)) : 0u, std::memory_order_release);
    }
  }
  // Ticket du fil courant sur cet objet, s'il y attend (une attente multiple en tient un par objet).
  const uint64_t* MyTicket() const {
    for (const auto& t : tls_tickets_) {
      if (t.first == this) return &t.second;
    }
    return nullptr;
  }
  bool eligible() const {
    const uint64_t* t = MyTicket();
    return !manual_reset_ && release_count_ > 0 && t && *t < release_boundary_;
  }
  bool released_by_earlier_set() const {
    const uint64_t* t = MyTicket();
    return manual_reset_ && t && *t < release_boundary_;
  }
  inline bool signaled() const override {
    return raised() || eligible() || released_by_earlier_set();
  }
  inline void post_execution() override {
    if (manual_reset_) {
      return;
    }
    if (eligible()) {
      --release_count_;
    } else {
      mark(false);
    }
  }
  void OnWaitEnter() override {
    tls_tickets_.emplace_back(this, next_ticket_++);
    ++waiters_;
  }
  void OnWaitExit() override {
    const uint64_t* t = MyTicket();
    const bool was_eligible = !manual_reset_ && t && *t < release_boundary_;
    --waiters_;
    std::erase_if(tls_tickets_, [this](const auto& e) { return e.first == this; });
    if (was_eligible && eligible_waiters_ > 0) {
      --eligible_waiters_;
    }
    // Reservations nobody eligible can take fold back into a plain signal, which
    // threads that started waiting after the Set can take: wake them.
    if (release_count_ > eligible_waiters_) {
      mark(true);
      release_count_ = eligible_waiters_;
      WakeWaiters();
    }
  }
  bool signal_;
  std::atomic<uint32_t>* guest_word_ = nullptr;  // SignalState de l'en-tête invité, gros-boutien
  const bool manual_reset_;
  uint32_t waiters_ = 0;
  uint32_t release_count_ = 0;
  uint32_t eligible_waiters_ = 0;
  uint64_t next_ticket_ = 0;
  uint64_t release_boundary_ = 0;
  static thread_local std::vector<std::pair<const PosixCondition<Event>*, uint64_t>> tls_tickets_;
};

thread_local std::vector<std::pair<const PosixCondition<Event>*, uint64_t>> PosixCondition<Event>::tls_tickets_;

template <>
class PosixCondition<Semaphore> : public PosixConditionBase {
 public:
  PosixCondition(uint32_t initial_count, uint32_t maximum_count)
      : count_(initial_count), maximum_count_(maximum_count) {}

  bool Signal() override { return Release(1, nullptr); }

  bool Release(uint32_t release_count, int* out_previous_count) {
    auto lock = std::unique_lock(mutex_);
    if (release_count > maximum_count_ - count_) {
      return false;
    }
    if (out_previous_count) {
      *out_previous_count = count_;
    }
    count_ += release_count;
    WakeWaiters();
    return true;
  }

 private:
  inline bool signaled() const override { return count_ > 0; }
  inline void post_execution() override {
    count_--;
  }
  uint32_t count_;
  const uint32_t maximum_count_;
};

// Annulation différée le temps d'une section qui ne doit pas être coupée (les fils sont annulables à tout instant).
class DeferCancel {
 public:
  DeferCancel() { pthread_setcanceltype(PTHREAD_CANCEL_DEFERRED, &previous_); }
  ~DeferCancel() { pthread_setcanceltype(previous_, nullptr); }
  DeferCancel(const DeferCancel&) = delete;
  DeferCancel& operator=(const DeferCancel&) = delete;

 private:
  int previous_ = PTHREAD_CANCEL_DEFERRED;
};

template <>
class PosixCondition<Mutant> : public PosixConditionBase {
 public:
  explicit PosixCondition(bool initial_owner) {
    if (initial_owner) {
      count_ = 1;
      owner_ = std::this_thread::get_id();
      Register();
    }
  }
  ~PosixCondition() override { Unregister(); }

  bool Signal() override { return Release(); }

  bool Release() {
    DeferCancel defer;
    {
      std::lock_guard lock(mutex_);
      if (count_ == 0 || owner_ != std::this_thread::get_id()) return false;
      if (count_ > 1) {
        --count_;
        return true;
      }
    }
    // Retiré de la liste avant d'être libre : le preneur suivant s'y inscrit pour lui-même.
    Unregister();
    std::lock_guard lock(mutex_);
    count_ = 0;
    owner_ = {};
    WakeWaiters();
    return true;
  }

  // Fin du fil courant : les mutants qu'il tient encore deviennent libres et « abandonnés » (l'attente suivante les obtient
  // et rend kAbandoned). Sans cela leurs attentes ne finissent jamais.
  static void AbandonOwned() {
    DeferCancel defer;
    std::lock_guard registry(registry_mutex());
    for (auto* mutant : owned_.mutants) {
      std::lock_guard lock(mutant->mutex_);
      mutant->count_ = 0;
      mutant->owner_ = {};
      mutant->abandoned_ = true;
      mutant->holder_ = nullptr;
      mutant->WakeWaiters();
    }
    owned_.mutants.clear();
  }

 private:
  // Mutants tenus par un fil. Son destructeur couvre les fils arrêtés par un autre (pthread_cancel).
  struct Owned {
    std::vector<PosixCondition*> mutants;
    ~Owned() { AbandonOwned(); }
  };

  // Protège les listes et holder_. Ordre : ce verrou, puis celui du mutant ; jamais l'inverse. Jamais détruit : le fil
  // principal rend ses mutants pendant la fin du processus.
  static RobustMutex& registry_mutex() {
    static auto* mutex = new RobustMutex();
    return *mutex;
  }
  void Register() {
    std::lock_guard registry(registry_mutex());
    if (holder_) return;  // prise récursive
    holder_ = &owned_;
    owned_.mutants.push_back(this);
  }
  void Unregister() {
    std::lock_guard registry(registry_mutex());
    if (!holder_) return;
    std::erase(holder_->mutants, this);
    holder_ = nullptr;
  }

  inline bool signaled() const override {
    return count_ == 0 || owner_ == std::this_thread::get_id();
  }
  inline void post_execution() override {
    count_++;
    owner_ = std::this_thread::get_id();
  }
  bool TakeAbandoned() override { return std::exchange(abandoned_, false); }
  void AfterWait() override { Register(); }

  uint32_t count_ = 0;
  std::thread::id owner_;
  bool abandoned_ = false;
  Owned* holder_ = nullptr;
  static thread_local Owned owned_;
};

thread_local PosixCondition<Mutant>::Owned PosixCondition<Mutant>::owned_;

template <>
class PosixCondition<Timer> : public PosixConditionBase {
 public:
  explicit PosixCondition(bool manual_reset)
      : callback_(nullptr), signal_(false), manual_reset_(manual_reset) {}

  virtual ~PosixCondition() { Cancel(); }

  bool Signal() override {
    std::lock_guard lock(mutex_);
    signal_ = true;
    WakeWaiters();
    return true;
  }

  void SetOnce(std::chrono::steady_clock::time_point due_time, std::function<void()> opt_callback) {
    Cancel();

    std::lock_guard lock(mutex_);

    callback_ = std::move(opt_callback);
    signal_ = false;
    wait_item_ = QueueTimerOnce(&CompletionRoutine, this, due_time);
  }

  void SetRepeating(std::chrono::steady_clock::time_point due_time,
                    std::chrono::milliseconds period, std::function<void()> opt_callback) {
    Cancel();

    std::lock_guard lock(mutex_);

    callback_ = std::move(opt_callback);
    signal_ = false;
    wait_item_ = QueueTimerRecurring(&CompletionRoutine, this, due_time, period);
  }

  void Cancel() {
    if (auto wait_item = wait_item_.lock()) {
      wait_item->Disarm();
    }
  }

  void* native_handle() const override {
    assert_always();
    return nullptr;
  }

 private:
  static void CompletionRoutine(void* userdata) {
    assert_not_null(userdata);
    auto timer = reinterpret_cast<PosixCondition<Timer>*>(userdata);
    timer->Signal();
    // As the callback may reset the timer, store local.
    std::function<void()> callback;
    {
      std::lock_guard lock(timer->mutex_);
      callback = timer->callback_;
    }
    if (callback) {
      callback();
    }
  }

 private:
  inline bool signaled() const override { return signal_; }
  inline void post_execution() override {
    if (!manual_reset_) {
      signal_ = false;
    }
  }
  std::weak_ptr<TimerQueueWaitItem> wait_item_;
  std::function<void()> callback_;
  bool signal_;  // Protected by mutex_
  const bool manual_reset_;
};

struct ThreadStartData {
  std::function<void()> start_routine;
  bool create_suspended;
  Thread* thread_obj;
};

template <>
class PosixCondition<Thread> : public PosixConditionBase {
  enum class State {
    kUninitialized,
    kRunning,
    kSuspended,
    kFinished,
  };

 public:
  PosixCondition()
      : thread_(0),
        signaled_(false),
        exit_code_(0),
        state_(State::kUninitialized),
        suspend_count_(0) {
    sem_init(&suspend_sem_, 0, 0);
  }
  bool Initialize(Thread::CreationParameters params, ThreadStartData* start_data) {
    start_data->create_suspended = params.create_suspended;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
      return false;
    if (pthread_attr_setstacksize(&attr, params.stack_size) != 0) {
      pthread_attr_destroy(&attr);
      return false;
    }
    if (params.initial_priority != 0) {
      sched_param sched{};
      sched.sched_priority = params.initial_priority + 1;
      if (pthread_attr_setschedpolicy(&attr, SCHED_FIFO) != 0) {
        pthread_attr_destroy(&attr);
        return false;
      }
      if (pthread_attr_setschedparam(&attr, &sched) != 0) {
        pthread_attr_destroy(&attr);
        return false;
      }
    }
    if (pthread_create(&thread_, &attr, ThreadStartRoutine, start_data) != 0) {
      thread_ = 0;  // pthread_create laisse un identifiant invalide derrière un échec
      pthread_attr_destroy(&attr);
      return false;
    }
    pthread_attr_destroy(&attr);
    return true;
  }

  /// Constructor for existing thread. This should only happen once called by
  /// Thread::GetCurrentThread() on the main thread
  explicit PosixCondition(pthread_t thread)
      : thread_(thread),
        signaled_(false),
        exit_code_(0),
        state_(State::kRunning),
        suspend_count_(0) {
    sem_init(&suspend_sem_, 0, 0);
  }

  virtual ~PosixCondition() {
    // Match Canary/Edge behavior.
    // Force-cancel/join from the condition destructor can self-join/crash
    // depending on shutdown ordering, so threads must be stopped explicitly.
    // Un fil que personne n'a attendu est détaché : sinon sa pile (16 Mio) et son descripteur restent réservés jusqu'à la
    // fin du processus. Permis depuis le fil lui-même (XThread::Exit rend la dernière référence en déroulant sa pile).
    if (thread_ && !joined_.exchange(true)) {
      pthread_detach(thread_);
    }
  }

  bool Signal() override { return true; }

  std::string name() const {
    WaitStarted();
    auto result = std::array<char, 17>{'\0'};
    std::unique_lock<std::mutex> lock(state_mutex_);
    if (state_ != State::kUninitialized && state_ != State::kFinished) {
      if (pthread_getname_np(thread_, result.data(), result.size() - 1) != 0) {
        assert_always();
      }
    }
    return std::string(result.data());
  }

  void set_name(const std::string& name) {
    WaitStarted();
    std::unique_lock<std::mutex> lock(state_mutex_);
    if (state_ != State::kUninitialized && state_ != State::kFinished) {
      pthread_setname_np(thread_, std::string(name).substr(0, 15).c_str());
    }
  }


  uint32_t system_id() const { return static_cast<uint32_t>(thread_); }

  uint64_t affinity_mask() {
    WaitStarted();
    cpu_set_t cpu_set;
    if (pthread_getaffinity_np(thread_, sizeof(cpu_set_t), &cpu_set) != 0) {
      assert_always();
    }
    uint64_t result = 0;
    for (int i = 0; i < std::min(CPU_SETSIZE, 64); i++) {
      if (CPU_ISSET(i, &cpu_set)) result |= uint64_t(1) << i;  // CPU_ISSET is an int: shifting it lost CPUs 32 and up
    }
    return result;
  }

  void set_affinity_mask(uint64_t mask) {
    WaitStarted();
    cpu_set_t cpu_set;
    CPU_ZERO(&cpu_set);
    for (auto i = 0u; i < 64; i++) {
      if (mask & (1ULL << i)) {
        CPU_SET(i, &cpu_set);
      }
    }
    if (pthread_setaffinity_np(thread_, sizeof(cpu_set_t), &cpu_set) != 0) {
      assert_always();
    }
  }

  int priority() {
    WaitStarted();
    int policy;
    sched_param param{};
    int ret = pthread_getschedparam(thread_, &policy, &param);
    if (ret != 0) {
      return -1;
    }

    return param.sched_priority;
  }

  void set_priority(int new_priority) {
    WaitStarted();
    sched_param param{};
    param.sched_priority = new_priority;
    int result = pthread_setschedparam(thread_, SCHED_FIFO, &param);
    if (result != 0) {
      switch (result) {
        case EPERM:
          // SCHED_FIFO demande CAP_SYS_NICE : sans lui les fils gardent la priorité ordinaire.
          RTSYS_DEBUG("set_priority: permission denied");
          break;
        case EINVAL:
          assert_always();
          break;
        default:
          RTSYS_WARN("set_priority: pthread_setschedparam failed ({})", result);
          break;
      }
    }
  }

  void QueueUserCallback(std::function<void()> callback) {
    WaitStarted();
    {
      std::lock_guard lock(alert_.mutex);
      user_callbacks_.push_back(std::move(callback));
      alert_.pending.store(true, std::memory_order_release);
      // Alertable waits drain this queue in normal thread context.
      if (alert_.waker) alert_.waker->Wake();
    }

    if (pthread_equal(thread_, pthread_self()) && alertable_state_) {
      DispatchQueuedUserCallbacks();
    }
  }

  bool DispatchQueuedUserCallbacks() {
    if (!alert_.pending.load(std::memory_order_acquire)) {
      return false;
    }

    std::function<void()> callback;
    {
      std::lock_guard lock(alert_.mutex);
      if (user_callbacks_.empty()) {
        alert_.pending.store(false, std::memory_order_release);
        return false;
      }
      callback = std::move(user_callbacks_.front());
      user_callbacks_.pop_front();
      alert_.pending.store(!user_callbacks_.empty(), std::memory_order_release);
    }
    if (callback) {
      callback();
    }
    return true;
  }

  bool Resume(uint32_t* out_previous_suspend_count = nullptr) {
    if (out_previous_suspend_count) {
      *out_previous_suspend_count = 0;
    }
    WaitStarted();
    std::unique_lock<std::mutex> lock(state_mutex_);
    if (suspend_count_ == 0) {
      return false;
    }
    if (out_previous_suspend_count) {
      *out_previous_suspend_count = suspend_count_;
    }
    --suspend_count_;
    if (suspend_count_ == 0 && state_ == State::kSuspended) {
      state_ = State::kRunning;
      // Async-signal-safe wakeup for WaitSuspended() from signal handler path.
      sem_post(suspend_sem_ptr());
    }
    state_signal_.notify_all();
    return true;
  }

  bool Suspend(uint32_t* out_previous_suspend_count = nullptr) {
    if (out_previous_suspend_count) {
      *out_previous_suspend_count = 0;
    }
    WaitStarted();
    bool is_current_thread = pthread_self() == thread_;
    bool already_suspended;
    {
      std::unique_lock<std::mutex> lock(state_mutex_);
      if (out_previous_suspend_count) {
        *out_previous_suspend_count = suspend_count_;
      }
      state_ = State::kSuspended;
      already_suspended = suspend_count_++ > 0;
    }

    if (is_current_thread) {
      WaitSuspended();
      return true;
    }
    // Déjà suspendu (par exemple créé suspendu) : un second signal laisserait un gestionnaire attendre un jeton que Resume
    // ne postera pas (un seul à 1 -> 0), le fil resterait parqué après le dernier Resume (amont d48a36c4).
    if (already_suspended) {
      return true;
    }

    int result = pthread_kill(thread_, GetSystemSignal(SignalType::kThreadSuspend));
    return result == 0;
  }

  void Terminate(int exit_code) {
    bool is_current_thread = pthread_self() == thread_;
    {
      std::unique_lock<std::mutex> lock(state_mutex_);
      if (state_ == State::kFinished) {
        if (is_current_thread) {
          // This is really bad. Some thread must have called Terminate() on us
          // just before we decided to terminate ourselves
          assert_always();
          for (;;) {
            // Wait for pthread_cancel() to actually happen.
          }
        }
        return;
      }
      state_ = State::kFinished;
    }
    if (is_current_thread) PosixCondition<Mutant>::AbandonOwned();  // avant que la fin du fil soit visible

    {
      std::lock_guard lock(mutex_);

      exit_code_ = exit_code;
      signaled_ = true;
      WakeWaiters();
    }
    if (is_current_thread) {
      pthread_exit(reinterpret_cast<void*>(exit_code));
    } else {
      if (pthread_cancel(thread_) != 0) {
        assert_always();
      }
    }
  }

  void WaitStarted() const {
    std::unique_lock<std::mutex> lock(state_mutex_);
    state_signal_.wait(lock, [this] { return state_ != State::kUninitialized; });
  }

  /// Uses sem_wait because it may be called from signal handler context.
  void WaitSuspended() {
    int ret;
    do {
      ret = sem_wait(suspend_sem_ptr());
    } while (ret == -1 && errno == EINTR);
  }

  void* native_handle() const override { return reinterpret_cast<void*>(thread_); }

 private:
  static void* ThreadStartRoutine(void* parameter);
  inline bool signaled() const override { return signaled_; }
  inline void post_execution() override {}
  // Hors des verrous de l'attente : le fil à joindre peut en avoir besoin pour se désinscrire (arrêté en pleine attente).
  void AfterWait() override {
    std::lock_guard lock(mutex_);  // un second fil en attente ne rend la main qu'une fois la jonction finie
    // Every satisfied wait gets here, and a thread object can be waited on many times: joining twice is undefined
    // (glibc lets it pass, bionic aborts on the invalid pthread_t).
    if (joined_.exchange(true)) {
      return;
    }
    if (thread_) {
      pthread_join(thread_, nullptr);
    }
    sem_destroy(&suspend_sem_);
  }
  pthread_t thread_;
  std::atomic<bool> joined_{false};
  bool signaled_;
  int exit_code_;
  State state_;             // Protected by state_mutex_
  uint32_t suspend_count_;  // Protected by state_mutex_
  sem_t suspend_sem_;
  sem_t* suspend_sem_ptr() { return &suspend_sem_; }
  mutable std::mutex state_mutex_;
  mutable std::condition_variable state_signal_;
  std::deque<std::function<void()>> user_callbacks_;
  AlertSource alert_;  // son verrou protège user_callbacks_
  AlertSource interrupt_;

 public:
  AlertSource* alert_source() { return &alert_; }
  AlertSource* interrupt_source() { return &interrupt_; }

  void Interrupt() {
    std::lock_guard lock(interrupt_.mutex);
    interrupt_.pending.store(true, std::memory_order_release);
    if (interrupt_.waker) interrupt_.waker->Wake();
  }
};

class PosixWaitHandle {
 public:
  virtual ~PosixWaitHandle();
  virtual PosixConditionBase& condition() = 0;
};

PosixWaitHandle::~PosixWaitHandle() = default;

thread_local PosixCondition<Thread>* current_thread_condition_ = nullptr;

bool DispatchCurrentThreadUserCallback() {
  if (!current_thread_condition_) {
    Thread::GetCurrentThread();
  }
  return current_thread_condition_ && current_thread_condition_->DispatchQueuedUserCallbacks();
}

namespace {

class ScopedAlertableState {
 public:
  explicit ScopedAlertableState(bool alertable) : alertable_(alertable) {
    if (alertable_) {
      alertable_state_ = true;
    }
  }
  ~ScopedAlertableState() {
    if (alertable_) {
      alertable_state_ = false;
    }
  }

 private:
  bool alertable_;
};

// Attente commune à toutes les fonctions publiques : alertable, elle rend kUserCallback après avoir exécuté un rappel en
// file. `to_signal` est signalé une seule fois, même si un rappel ou l'échéance interrompt l'attente.
std::pair<WaitResult, size_t> WaitOn(PosixConditionBase::Objects conditions, bool wait_all, bool is_alertable,
                                     WaitDeadline deadline, PosixConditionBase* to_signal = nullptr) {
  AlertSource* interrupt = nullptr;
  if (interruptible_) {
    if (!current_thread_condition_) Thread::GetCurrentThread();
    interrupt = current_thread_condition_->interrupt_source();
  }
  if (!is_alertable) {
    return PosixConditionBase::WaitUntil(conditions, wait_all, deadline, nullptr, to_signal, interrupt);
  }

  ScopedAlertableState alertable_state_guard(true);
  while (true) {
    if (DispatchCurrentThreadUserCallback()) {
      if (to_signal) to_signal->Signal();
      return {WaitResult::kUserCallback, 0};
    }
    auto result = PosixConditionBase::WaitUntil(conditions, wait_all, deadline,
                                                current_thread_condition_->alert_source(), to_signal, interrupt);
    if (result.first != WaitResult::kUserCallback) return result;
    to_signal = nullptr;
  }
}

}  // namespace

// This wraps a condition object as our handle because posix has no single
// native handle for higher level concurrency constructs such as semaphores
template <typename T>
class PosixConditionHandle : public T, public PosixWaitHandle {
 public:
  PosixConditionHandle() = default;
  explicit PosixConditionHandle(bool);
  explicit PosixConditionHandle(pthread_t thread);
  PosixConditionHandle(bool manual_reset, bool initial_state);
  PosixConditionHandle(uint32_t initial_count, uint32_t maximum_count);
  ~PosixConditionHandle() override = default;

  PosixCondition<T>& condition() override { return handle_; }
  void* native_handle() const override { return handle_.native_handle(); }

 protected:
  PosixCondition<T> handle_;
  friend PosixCondition<T>;
};

template <>
PosixConditionHandle<Semaphore>::PosixConditionHandle(uint32_t initial_count,
                                                      uint32_t maximum_count)
    : handle_(initial_count, maximum_count) {}

template <>
PosixConditionHandle<Mutant>::PosixConditionHandle(bool initial_owner) : handle_(initial_owner) {}

template <>
PosixConditionHandle<Timer>::PosixConditionHandle(bool manual_reset) : handle_(manual_reset) {}

template <>
PosixConditionHandle<Event>::PosixConditionHandle(bool manual_reset, bool initial_state)
    : handle_(manual_reset, initial_state) {}

template <>
PosixConditionHandle<Thread>::PosixConditionHandle(pthread_t thread) : handle_(thread) {}

InterruptibleScope::InterruptibleScope() : previous_(interruptible_) { interruptible_ = true; }
InterruptibleScope::~InterruptibleScope() { interruptible_ = previous_; }

void InterruptibleSleep(std::chrono::microseconds duration) {
  InterruptibleScope interruptible;
  WaitOn({}, false, false, std::chrono::steady_clock::now() + duration);
}

SleepResult AlertableSleep(std::chrono::microseconds duration) {
  const auto result = WaitOn({}, false, true, std::chrono::steady_clock::now() + duration);
  return result.first == WaitResult::kUserCallback ? SleepResult::kAlerted : SleepResult::kSuccess;
}

WaitResult Wait(WaitHandle* wait_handle, bool is_alertable, std::chrono::milliseconds timeout) {
  auto posix_wait_handle = dynamic_cast<PosixWaitHandle*>(wait_handle);
  if (posix_wait_handle == nullptr) {
    return WaitResult::kFailed;
  }
  PosixConditionBase* condition = &posix_wait_handle->condition();
  return WaitOn({&condition, 1}, false, is_alertable, DeadlineFromTimeout(timeout)).first;
}

WaitResult SignalAndWait(WaitHandle* wait_handle_to_signal, WaitHandle* wait_handle_to_wait_on,
                         bool is_alertable, std::chrono::milliseconds timeout) {
  auto posix_wait_handle_to_signal = dynamic_cast<PosixWaitHandle*>(wait_handle_to_signal);
  auto posix_wait_handle_to_wait_on = dynamic_cast<PosixWaitHandle*>(wait_handle_to_wait_on);
  if (posix_wait_handle_to_signal == nullptr || posix_wait_handle_to_wait_on == nullptr) {
    return WaitResult::kFailed;
  }
  PosixConditionBase* condition = &posix_wait_handle_to_wait_on->condition();
  return WaitOn({&condition, 1}, false, is_alertable, DeadlineFromTimeout(timeout),
                &posix_wait_handle_to_signal->condition())
      .first;
}

std::pair<WaitResult, size_t> WaitMultiple(WaitHandle* wait_handles[], size_t wait_handle_count,
                                           bool wait_all, bool is_alertable,
                                           std::chrono::milliseconds timeout) {
  assert_true(wait_handle_count > 0);
  std::vector<PosixConditionBase*> conditions;
  conditions.reserve(wait_handle_count);
  for (size_t i = 0u; i < wait_handle_count; ++i) {
    auto handle = dynamic_cast<PosixWaitHandle*>(wait_handles[i]);
    if (handle == nullptr) {
      return std::make_pair(WaitResult::kFailed, 0);
    }
    conditions.push_back(&handle->condition());
  }
  return WaitOn(conditions, wait_all, is_alertable, DeadlineFromTimeout(timeout));
}

class PosixEvent : public PosixConditionHandle<Event> {
 public:
  PosixEvent(bool manual_reset, bool initial_state)
      : PosixConditionHandle(manual_reset, initial_state) {}
  ~PosixEvent() override = default;
  bool Set() override { return handle_.Set(); }
  bool Reset() override { return handle_.Reset(); }
  void ShareGuestSignal(std::atomic<uint32_t>* word) override { handle_.ShareGuestSignal(word); }
  bool Pulse() override {
    using namespace std::chrono_literals;
    const bool was_signaled = handle_.Set();
    MaybeYield();
    Sleep(10us);
    handle_.Reset();
    return was_signaled;
  }
};

std::unique_ptr<Event> Event::CreateManualResetEvent(bool initial_state) {
  return std::make_unique<PosixEvent>(true, initial_state);
}

std::unique_ptr<Event> Event::CreateAutoResetEvent(bool initial_state) {
  return std::make_unique<PosixEvent>(false, initial_state);
}

class PosixSemaphore : public PosixConditionHandle<Semaphore> {
 public:
  PosixSemaphore(int initial_count, int maximum_count)
      : PosixConditionHandle(static_cast<uint32_t>(initial_count),
                             static_cast<uint32_t>(maximum_count)) {}
  ~PosixSemaphore() override = default;
  bool Release(int release_count, int* out_previous_count) override {
    if (release_count < 1) {
      return false;
    }
    return handle_.Release(static_cast<uint32_t>(release_count), out_previous_count);
  }
};

std::unique_ptr<Semaphore> Semaphore::Create(int initial_count, int maximum_count) {
  if (initial_count < 0 || initial_count > maximum_count || maximum_count <= 0) {
    return nullptr;
  }
  return std::make_unique<PosixSemaphore>(initial_count, maximum_count);
}

class PosixMutant : public PosixConditionHandle<Mutant> {
 public:
  explicit PosixMutant(bool initial_owner) : PosixConditionHandle(initial_owner) {}
  ~PosixMutant() override = default;
  bool Release() override { return handle_.Release(); }
};

std::unique_ptr<Mutant> Mutant::Create(bool initial_owner) {
  return std::make_unique<PosixMutant>(initial_owner);
}

class PosixTimer : public PosixConditionHandle<Timer> {
  using WClock_ = Timer::WClock_;
  using GClock_ = Timer::GClock_;

 public:
  explicit PosixTimer(bool manual_reset) : PosixConditionHandle(manual_reset) {}
  ~PosixTimer() override = default;

  bool SetOnceAfter(runtime::chrono::hundrednanoseconds rel_time,
                    std::function<void()> opt_callback = nullptr) override {
    return SetOnceAt(GClock_::now() + rel_time, std::move(opt_callback));
  }
  bool SetOnceAt(WClock_::time_point due_time,
                 std::function<void()> opt_callback = nullptr) override {
    return SetOnceAt(std::chrono::clock_cast<GClock_>(due_time), std::move(opt_callback));
  };
  bool SetOnceAt(GClock_::time_point due_time,
                 std::function<void()> opt_callback = nullptr) override {
    handle_.SetOnce(due_time, std::move(opt_callback));
    return true;
  }

  bool SetRepeatingAfter(runtime::chrono::hundrednanoseconds rel_time, std::chrono::milliseconds period,
                         std::function<void()> opt_callback = nullptr) override {
    return SetRepeatingAt(GClock_::now() + rel_time, period, std::move(opt_callback));
  }
  bool SetRepeatingAt(WClock_::time_point due_time, std::chrono::milliseconds period,
                      std::function<void()> opt_callback = nullptr) override {
    return SetRepeatingAt(std::chrono::clock_cast<GClock_>(due_time), period,
                          std::move(opt_callback));
  }
  bool SetRepeatingAt(GClock_::time_point due_time, std::chrono::milliseconds period,
                      std::function<void()> opt_callback = nullptr) override {
    handle_.SetRepeating(due_time, period, std::move(opt_callback));
    return true;
  }
  bool Cancel() override {
    handle_.Cancel();
    return true;
  }
};

std::unique_ptr<Timer> Timer::CreateManualResetTimer() {
  return std::make_unique<PosixTimer>(true);
}

std::unique_ptr<Timer> Timer::CreateSynchronizationTimer() {
  return std::make_unique<PosixTimer>(false);
}

class PosixThread : public PosixConditionHandle<Thread> {
 public:
  PosixThread() = default;
  explicit PosixThread(pthread_t thread) : PosixConditionHandle(thread) {}
  ~PosixThread() override = default;

  bool Initialize(CreationParameters params, std::function<void()> start_routine) {
    auto start_data = new ThreadStartData({std::move(start_routine), false, this});
    return handle_.Initialize(params, start_data);
  }

  void set_name(std::string name) override {
    handle_.WaitStarted();
    Thread::set_name(name);
    if (name.length() > 15) {
      name = name.substr(0, 15);
    }
    handle_.set_name(name);
  }

  uint32_t system_id() const override { return handle_.system_id(); }

  uint64_t affinity_mask() override { return handle_.affinity_mask(); }
  void set_affinity_mask(uint64_t mask) override { handle_.set_affinity_mask(mask); }

  int priority() override { return handle_.priority(); }
  void set_priority(int new_priority) override { handle_.set_priority(new_priority); }

  void QueueUserCallback(std::function<void()> callback) override {
    handle_.QueueUserCallback(std::move(callback));
  }
  void Interrupt() override { handle_.Interrupt(); }

  bool Resume(uint32_t* out_previous_suspend_count) override {
    return handle_.Resume(out_previous_suspend_count);
  }

  bool Suspend(uint32_t* out_previous_suspend_count) override {
    return handle_.Suspend(out_previous_suspend_count);
  }

  void Terminate(int exit_code) override { handle_.Terminate(exit_code); }

  void WaitSuspended() { handle_.WaitSuspended(); }
};

thread_local PosixThread* current_thread_ = nullptr;

// Alternate stack for the fault handlers (SA_ONSTACK) of one thread. Without it the kernel cannot deliver SIGSEGV on an
// exhausted stack (runaway guest recursion, fiber guard page): the process dies without a crash trace.
class SignalStack {
 public:
  SignalStack() {
    void* memory = mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (memory == MAP_FAILED)
      return;
    stack_t stack{};
    stack.ss_sp = memory;
    stack.ss_size = kSize;
    if (sigaltstack(&stack, nullptr) == 0) {
      memory_ = memory;
    } else {
      munmap(memory, kSize);
    }
  }
  ~SignalStack() {
    if (!memory_)
      return;
    stack_t disable{};
    disable.ss_flags = SS_DISABLE;
    // Refused while running on it (thread ended from a handler): leave it mapped.
    if (sigaltstack(&disable, nullptr) == 0)
      munmap(memory_, kSize);
  }
  SignalStack(const SignalStack&) = delete;
  SignalStack& operator=(const SignalStack&) = delete;

 private:
  static constexpr size_t kSize = 256 * 1024;  // committed on use only
  void* memory_ = nullptr;
};

void* PosixCondition<Thread>::ThreadStartRoutine(void* parameter) {
  if (pthread_setcanceltype(PTHREAD_CANCEL_ASYNCHRONOUS, nullptr) != 0) {
    assert_always();
  }
  set_current_thread_name("");
  SignalStack signal_stack;

  auto start_data = static_cast<ThreadStartData*>(parameter);
  assert_not_null(start_data);
  assert_not_null(start_data->thread_obj);

  auto thread = dynamic_cast<PosixThread*>(start_data->thread_obj);
  auto start_routine = std::move(start_data->start_routine);
  auto create_suspended = start_data->create_suspended;
  delete start_data;

  current_thread_ = thread;
  current_thread_condition_ = &thread->handle_;
  {
    std::unique_lock<std::mutex> lock(thread->handle_.state_mutex_);
    thread->handle_.state_ = create_suspended ? State::kSuspended : State::kRunning;
    // Arm the suspend counter in the SAME critical section that publishes the
    // started state. Resume() only waits for state_ != kUninitialized, so if it
    // observed the state published here while suspend_count_ was still 0 it
    // would take the "not suspended" path, return false without decrementing,
    // and the wait below would then never be satisfied.
    if (create_suspended) {
      thread->handle_.suspend_count_ = 1;
    }
    thread->handle_.state_signal_.notify_all();
  }

  if (create_suspended) {
    std::unique_lock<std::mutex> lock(thread->handle_.state_mutex_);
    thread->handle_.state_signal_.wait(lock,
                                       [thread] { return thread->handle_.suspend_count_ == 0; });
  }

  start_routine();
  PosixCondition<Mutant>::AbandonOwned();  // avant que la fin du fil soit visible

  {
    std::unique_lock<std::mutex> lock(thread->handle_.state_mutex_);
    thread->handle_.state_ = State::kFinished;
  }

  {
    std::unique_lock lock(thread->handle_.mutex_);
    thread->handle_.exit_code_ = 0;
    thread->handle_.signaled_ = true;
    thread->handle_.WakeWaiters();
  }

  current_thread_ = nullptr;
  current_thread_condition_ = nullptr;
  return nullptr;
}

std::unique_ptr<Thread> Thread::Create(CreationParameters params,
                                       std::function<void()> start_routine) {
  install_signal_handler(SignalType::kThreadSuspend);
  auto thread = std::make_unique<PosixThread>();
  if (!thread->Initialize(params, std::move(start_routine)))
    return nullptr;
  assert_not_null(thread);
  return thread;
}

Thread* Thread::GetCurrentThread() {
  if (current_thread_) {
    return current_thread_;
  }

  // Threads not created by Thread::Create (typically main thread) still need
  // process-wide signal handlers used by suspend/APC machinery.
  install_signal_handler(SignalType::kThreadSuspend);

  // Should take this route only for threads not created by Thread::Create.
  // The only thread not created by Thread::Create should be the main thread.
  pthread_t handle = pthread_self();

  current_thread_ = new PosixThread(handle);
  current_thread_condition_ = &current_thread_->condition();
  // TODO(bwrsandman): Disabling deleting thread_local current thread to prevent
  //                   assert in destructor. Since this is thread local, the
  //                   "memory leaking" is controlled.
  // atexit([] { delete current_thread_; });

  return current_thread_;
}

void Thread::Exit(int exit_code) {
  if (current_thread_) {
    current_thread_->Terminate(exit_code);
  } else {
    // Should only happen with the main thread
    pthread_exit(reinterpret_cast<void*>(exit_code));
  }
  // Function must not return
  assert_always();
}

// Linux keeps 15 characters and rejects longer names (ERANGE): truncate.
static std::string ShortThreadName(const std::string_view name) {
  return std::string(name.substr(0, 15));
}

void set_current_thread_name(const std::string_view name) {
  pthread_setname_np(pthread_self(), ShortThreadName(name).c_str());
}

static void signal_handler(int signal, siginfo_t* /*info*/, void* /*context*/) {
  switch (GetSystemSignalType(signal)) {
    case SignalType::kThreadSuspend: {
      if (!current_thread_) {
        return;
      }
      current_thread_->WaitSuspended();
    } break;
    default:
      assert_always();
  }
}

}  // namespace runtime::thread
