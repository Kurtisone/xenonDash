/**
 * @file        cvar_test.cpp
 * @brief       Unit tests for the cvar system
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#include <cstdlib>
#include <filesystem>
#include <fstream>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <runtime/cvar.h>

// Test cvars
RTCVAR_DEFINE_BOOL(test_bool_flag, false, "Test", "Test boolean flag");
RTCVAR_DEFINE_INT32(test_int32_flag, 42, "Test", "Test int32 flag");
RTCVAR_DEFINE_STRING(test_string_flag, "default", "Test", "Test string flag");
RTCVAR_DEFINE_DOUBLE(test_double_flag, 3.14, "Test", "Test double flag");
RTCVAR_DEFINE_INT32(test_ranged_flag, 5, "Test", "Test ranged flag").range(1, 10);
RTCVAR_DEFINE_STRING(test_enum_flag, "low", "Test", "Test enum-like flag")
    .allowed({"low", "medium", "high"});
RTCVAR_DEFINE_STRING(test_init_only_flag, "initial", "Test", "Init-only flag")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly);
RTCVAR_DEFINE_BOOL(test_restart_flag, false, "Test", "Requires restart")
    .lifecycle(runtime::cvar::Lifecycle::kRequiresRestart);

// Command dispatch test fixtures.
static int g_noarg_cmd_calls = 0;
static std::string g_args_cmd_received;
RTCVAR_DEFINE_COMMAND(
    test_noarg_cmd, []() { ++g_noarg_cmd_calls; }, "Test", "No-arg test command");
RTCVAR_DEFINE_COMMAND_ARGS(
    test_args_cmd, [](std::string_view a) { g_args_cmd_received = std::string(a); }, "Test",
    "Arg test command");

TEST_CASE("cvar registry stores flag metadata", "[cvar]") {
  auto flags = runtime::cvar::ListFlags();

  SECTION("Flags are registered") {
    REQUIRE(flags.size() > 0);

    bool found_bool = false;
    bool found_int32 = false;
    bool found_string = false;

    for (const auto& name : flags) {
      if (name == "test_bool_flag")
        found_bool = true;
      if (name == "test_int32_flag")
        found_int32 = true;
      if (name == "test_string_flag")
        found_string = true;
    }

    CHECK(found_bool);
    CHECK(found_int32);
    CHECK(found_string);
  }
}

TEST_CASE("cvar RTCVAR_SET and RTCVAR_GET macros", "[cvar]") {
  SECTION("Set and get boolean flag") {
    RTCVAR_SET(test_bool_flag, true);
    CHECK(RTCVAR_GET(test_bool_flag) == true);

    RTCVAR_SET(test_bool_flag, false);
    CHECK(RTCVAR_GET(test_bool_flag) == false);
  }

  SECTION("Set and get int32 flag") {
    RTCVAR_SET(test_int32_flag, 123);
    CHECK(RTCVAR_GET(test_int32_flag) == 123);
  }

  SECTION("Set and get string flag") {
    RTCVAR_SET(test_string_flag, "hello world");
    CHECK(RTCVAR_GET(test_string_flag) == "hello world");
  }

  SECTION("Set and get double flag") {
    RTCVAR_SET(test_double_flag, 2.718);
    CHECK(RTCVAR_GET(test_double_flag) == Catch::Approx(2.718));
  }
}

TEST_CASE("cvar SetFlagByName and GetFlagByName string API", "[cvar]") {
  SECTION("Set and get by name with string conversion") {
    REQUIRE(runtime::cvar::SetFlagByName("test_bool_flag", "true"));
    CHECK(runtime::cvar::GetFlagByName("test_bool_flag") == "true");

    REQUIRE(runtime::cvar::SetFlagByName("test_int32_flag", "456"));
    CHECK(runtime::cvar::GetFlagByName("test_int32_flag") == "456");

    REQUIRE(runtime::cvar::SetFlagByName("test_string_flag", "test value"));
    CHECK(runtime::cvar::GetFlagByName("test_string_flag") == "test value");
  }

  SECTION("Unknown flag returns false") {
    CHECK_FALSE(runtime::cvar::SetFlagByName("nonexistent_flag", "value"));
    CHECK(runtime::cvar::GetFlagByName("nonexistent_flag").empty());
  }
}

TEST_CASE("cvar boolean parsing accepts multiple formats", "[cvar]") {
  // This test specifically tests the string-based SetFlagByName API
  // which parses string representations into native types
  SECTION("true values") {
    runtime::cvar::SetFlagByName("test_bool_flag", "true");
    CHECK(RTCVAR_GET(test_bool_flag) == true);

    runtime::cvar::SetFlagByName("test_bool_flag", "1");
    CHECK(RTCVAR_GET(test_bool_flag) == true);

    runtime::cvar::SetFlagByName("test_bool_flag", "yes");
    CHECK(RTCVAR_GET(test_bool_flag) == true);
  }

  SECTION("false values") {
    runtime::cvar::SetFlagByName("test_bool_flag", "false");
    CHECK(RTCVAR_GET(test_bool_flag) == false);

    runtime::cvar::SetFlagByName("test_bool_flag", "0");
    CHECK(RTCVAR_GET(test_bool_flag) == false);

    runtime::cvar::SetFlagByName("test_bool_flag", "no");
    CHECK(RTCVAR_GET(test_bool_flag) == false);
  }
}

TEST_CASE("cvar ListFlagsByCategory", "[cvar]") {
  auto test_flags = runtime::cvar::ListFlagsByCategory("Test");

  CHECK(test_flags.size() >= 4);

  bool found = false;
  for (const auto& name : test_flags) {
    if (name == "test_bool_flag") {
      found = true;
      break;
    }
  }
  CHECK(found);
}

TEST_CASE("cvar GetFlagInfo returns metadata", "[cvar]") {
  auto* info = runtime::cvar::GetFlagInfo("test_int32_flag");

  REQUIRE(info != nullptr);
  CHECK(info->name == "test_int32_flag");
  CHECK(info->type == runtime::cvar::FlagType::Int32);
  CHECK(info->category == "Test");
  CHECK(info->default_value == "42");
  CHECK(info->lifecycle == runtime::cvar::Lifecycle::kHotReload);

  SECTION("Unknown flag returns nullptr") {
    CHECK(runtime::cvar::GetFlagInfo("nonexistent") == nullptr);
  }
}

TEST_CASE("cvar TOML config loading", "[cvar]") {
  runtime::cvar::testing::ResetAllForTesting();

  auto temp_dir = std::filesystem::temp_directory_path();
  auto config_path = temp_dir / "test_config.toml";

  SECTION("Load flat config") {
    std::ofstream file(config_path);
    file << "test_bool_flag = true\n";
    file << "test_int32_flag = 999\n";
    file << "test_string_flag = \"from config\"\n";
    file.close();

    // Set initial values using RTCVAR_SET
    RTCVAR_SET(test_bool_flag, false);
    RTCVAR_SET(test_int32_flag, 0);
    RTCVAR_SET(test_string_flag, "");

    runtime::cvar::LoadConfig(config_path);

    CHECK(RTCVAR_GET(test_bool_flag) == true);
    CHECK(RTCVAR_GET(test_int32_flag) == 999);
    CHECK(RTCVAR_GET(test_string_flag) == "from config");

    std::filesystem::remove(config_path);
  }

  SECTION("Nonexistent config is handled gracefully") {
    auto missing = temp_dir / "nonexistent.toml";
    runtime::cvar::LoadConfig(missing);
  }
}

TEST_CASE("cvar config replays values for flags registered after loading", "[cvar]") {
  runtime::cvar::testing::ResetAllForTesting();

  auto config_path = std::filesystem::temp_directory_path() / "test_deferred_cvar.toml";
  {
    std::ofstream file(config_path);
    file << "test_deferred_flag = \"F10\"\n";
  }

  runtime::cvar::LoadConfig(config_path);
  char argv0[] = "cvar_test";
  char* argv[] = {argv0};
  runtime::cvar::Init(1, argv);
  std::string value = "F7";
  {
    runtime::cvar::FlagRegistrar registrar({
        .name = "test_deferred_flag",
        .type = runtime::cvar::FlagType::String,
        .category = "Test",
        .description = "Late registered test flag",
        .setter =
            [&value](std::string_view new_value) {
              value = new_value;
              return true;
            },
        .getter = [&value]() { return value; },
        .default_value = "F7",
    });

    CHECK(value == "F10");
  }

  std::filesystem::remove(config_path);
  runtime::cvar::testing::ResetAllForTesting();
}

namespace {

void SetTestEnv(const char* name, const char* value) {
#ifdef _WIN32
  _putenv_s(name, value);
#else
  if (*value == '\0') {
    unsetenv(name);
  } else {
    setenv(name, value, 1);
  }
#endif
}

}  // namespace

TEST_CASE("cvar source precedence", "[cvar]") {
  runtime::cvar::testing::ResetAllForTesting();

  auto config_path = std::filesystem::temp_directory_path() / "test_precedence.toml";
  {
    std::ofstream file(config_path);
    file << "test_string_flag = \"from config\"\n";
    file << "test_int32_flag = 111\n";
  }

  SECTION("Command line beats the config file regardless of load order") {
    char argv0[] = "cvar_test";
    char arg1[] = "--test_string_flag=from cmdline";
    char* argv[] = {argv0, arg1};
    runtime::cvar::Init(2, argv);

    runtime::cvar::LoadConfig(config_path);

    CHECK(RTCVAR_GET(test_string_flag) == "from cmdline");
    CHECK(runtime::cvar::GetFlagSource("test_string_flag") == runtime::cvar::Source::kCommandLine);

    // A flag the command line did not mention still takes the config value
    CHECK(RTCVAR_GET(test_int32_flag) == 111);
    CHECK(runtime::cvar::GetFlagSource("test_int32_flag") == runtime::cvar::Source::kConfig);
  }

  SECTION("Command line beats the environment") {
    SetTestEnv("RT_TEST_INT32_FLAG", "222");

    char argv0[] = "cvar_test";
    char arg1[] = "--test_int32_flag=333";
    char* argv[] = {argv0, arg1};
    runtime::cvar::Init(2, argv);
    runtime::cvar::ApplyEnvironment();

    CHECK(RTCVAR_GET(test_int32_flag) == 333);
    CHECK(runtime::cvar::GetFlagSource("test_int32_flag") == runtime::cvar::Source::kCommandLine);

    SetTestEnv("RT_TEST_INT32_FLAG", "");
  }

  SECTION("Environment beats the config file") {
    SetTestEnv("RT_TEST_INT32_FLAG", "222");

    runtime::cvar::ApplyEnvironment();
    runtime::cvar::LoadConfig(config_path);

    CHECK(RTCVAR_GET(test_int32_flag) == 222);
    CHECK(runtime::cvar::GetFlagSource("test_int32_flag") == runtime::cvar::Source::kEnvironment);

    SetTestEnv("RT_TEST_INT32_FLAG", "");
  }

  SECTION("Runtime writes beat every startup source") {
    char argv0[] = "cvar_test";
    char arg1[] = "--test_string_flag=from cmdline";
    char* argv[] = {argv0, arg1};
    runtime::cvar::Init(2, argv);

    REQUIRE(runtime::cvar::SetFlagByName("test_string_flag", "from console"));
    CHECK(RTCVAR_GET(test_string_flag) == "from console");
    CHECK(runtime::cvar::GetFlagSource("test_string_flag") == runtime::cvar::Source::kRuntime);
  }

  SECTION("Boolean negation from the command line beats the config file") {
    {
      std::ofstream file(config_path);
      file << "test_bool_flag = true\n";
    }

    char argv0[] = "cvar_test";
    char arg1[] = "--no-test_bool_flag";
    char* argv[] = {argv0, arg1};
    runtime::cvar::Init(2, argv);

    runtime::cvar::LoadConfig(config_path);

    CHECK(RTCVAR_GET(test_bool_flag) == false);
  }

  std::filesystem::remove(config_path);
  runtime::cvar::testing::ResetAllForTesting();
}

TEST_CASE("cvar precedence holds for flags registered after startup", "[cvar]") {
  runtime::cvar::testing::ResetAllForTesting();

  auto config_path = std::filesystem::temp_directory_path() / "test_late_precedence.toml";
  {
    std::ofstream file(config_path);
    file << "test_late_flag = \"from config\"\n";
  }

  runtime::cvar::LoadConfig(config_path);

  char argv0[] = "cvar_test";
  char arg1[] = "--test_late_flag=from cmdline";
  char* argv[] = {argv0, arg1};
  runtime::cvar::Init(2, argv);

  std::string value = "default";
  {
    runtime::cvar::FlagRegistrar registrar({
        .name = "test_late_flag",
        .type = runtime::cvar::FlagType::String,
        .category = "Test",
        .description = "Late registered flag",
        .setter =
            [&value](std::string_view new_value) {
              value = new_value;
              return true;
            },
        .getter = [&value]() { return value; },
        .default_value = "default",
    });

    CHECK(value == "from cmdline");
  }

  std::filesystem::remove(config_path);
  runtime::cvar::testing::ResetAllForTesting();
}

TEST_CASE("cvar range validation", "[cvar]") {
  SECTION("Value within range succeeds") {
    REQUIRE(runtime::cvar::SetFlagByName("test_ranged_flag", "5"));
    CHECK(RTCVAR_GET(test_ranged_flag) == 5);

    REQUIRE(runtime::cvar::SetFlagByName("test_ranged_flag", "1"));
    CHECK(RTCVAR_GET(test_ranged_flag) == 1);

    REQUIRE(runtime::cvar::SetFlagByName("test_ranged_flag", "10"));
    CHECK(RTCVAR_GET(test_ranged_flag) == 10);
  }

  SECTION("Value outside range fails") {
    RTCVAR_SET(test_ranged_flag, 5);  // Reset to known value

    CHECK_FALSE(runtime::cvar::SetFlagByName("test_ranged_flag", "0"));
    CHECK(RTCVAR_GET(test_ranged_flag) == 5);  // Unchanged

    CHECK_FALSE(runtime::cvar::SetFlagByName("test_ranged_flag", "11"));
    CHECK(RTCVAR_GET(test_ranged_flag) == 5);  // Unchanged
  }
}

TEST_CASE("cvar allowed values validation", "[cvar]") {
  SECTION("Allowed value succeeds") {
    REQUIRE(runtime::cvar::SetFlagByName("test_enum_flag", "low"));
    CHECK(RTCVAR_GET(test_enum_flag) == "low");

    REQUIRE(runtime::cvar::SetFlagByName("test_enum_flag", "medium"));
    CHECK(RTCVAR_GET(test_enum_flag) == "medium");

    REQUIRE(runtime::cvar::SetFlagByName("test_enum_flag", "high"));
    CHECK(RTCVAR_GET(test_enum_flag) == "high");
  }

  SECTION("Disallowed value fails") {
    RTCVAR_SET(test_enum_flag, "low");  // Reset

    CHECK_FALSE(runtime::cvar::SetFlagByName("test_enum_flag", "ultra"));
    CHECK(RTCVAR_GET(test_enum_flag) == "low");  // Unchanged
  }
}

TEST_CASE("cvar lifecycle enforcement", "[cvar]") {
  // Note: This test must run before FinalizeInit is called elsewhere,
  // or use testing utilities to reset state

  SECTION("InitOnly flag can be set before finalization") {
    // Assuming not finalized yet in test context
    if (!runtime::cvar::IsFinalized()) {
      REQUIRE(runtime::cvar::SetFlagByName("test_init_only_flag", "modified"));
      CHECK(RTCVAR_GET(test_init_only_flag) == "modified");
    }
  }
}

TEST_CASE("cvar restart tracking", "[cvar]") {
  // Clear any existing pending flags
  runtime::cvar::ClearPendingRestartFlags();

  SECTION("Changing RequiresRestart flag tracks it") {
    auto pending = runtime::cvar::GetPendingRestartFlags();
    CHECK(pending.empty());

    REQUIRE(runtime::cvar::SetFlagByName("test_restart_flag", "true"));

    pending = runtime::cvar::GetPendingRestartFlags();
    REQUIRE(pending.size() == 1);
    CHECK(pending[0] == "test_restart_flag");
  }

  SECTION("ClearPendingRestartFlags clears the list") {
    runtime::cvar::SetFlagByName("test_restart_flag", "true");
    CHECK_FALSE(runtime::cvar::GetPendingRestartFlags().empty());

    runtime::cvar::ClearPendingRestartFlags();
    CHECK(runtime::cvar::GetPendingRestartFlags().empty());
  }
}

TEST_CASE("cvar ListFlagsByLifecycle", "[cvar]") {
  auto init_only = runtime::cvar::ListFlagsByLifecycle(runtime::cvar::Lifecycle::kInitOnly);
  auto restart = runtime::cvar::ListFlagsByLifecycle(runtime::cvar::Lifecycle::kRequiresRestart);

  bool found_init =
      std::find(init_only.begin(), init_only.end(), "test_init_only_flag") != init_only.end();
  bool found_restart =
      std::find(restart.begin(), restart.end(), "test_restart_flag") != restart.end();

  CHECK(found_init);
  CHECK(found_restart);
}

TEST_CASE("cvar reset and diff utilities", "[cvar]") {
  SECTION("HasNonDefaultValue detects changes") {
    RTCVAR_SET(test_int32_flag, 42);  // Reset to default
    CHECK_FALSE(runtime::cvar::HasNonDefaultValue("test_int32_flag"));

    RTCVAR_SET(test_int32_flag, 100);
    CHECK(runtime::cvar::HasNonDefaultValue("test_int32_flag"));
  }

  SECTION("ResetToDefault restores default value") {
    RTCVAR_SET(test_int32_flag, 100);
    CHECK(RTCVAR_GET(test_int32_flag) == 100);

    runtime::cvar::ResetToDefault("test_int32_flag");
    CHECK(RTCVAR_GET(test_int32_flag) == 42);
  }

  SECTION("ListModifiedFlags returns changed flags") {
    RTCVAR_SET(test_int32_flag, 42);    // Default
    RTCVAR_SET(test_bool_flag, false);  // Default

    auto modified = runtime::cvar::ListModifiedFlags();
    bool found_int =
        std::find(modified.begin(), modified.end(), "test_int32_flag") != modified.end();
    CHECK_FALSE(found_int);

    RTCVAR_SET(test_int32_flag, 999);
    modified = runtime::cvar::ListModifiedFlags();
    found_int = std::find(modified.begin(), modified.end(), "test_int32_flag") != modified.end();
    CHECK(found_int);
  }
}

TEST_CASE("cvar testing utilities", "[cvar]") {
  SECTION("ResetAllForTesting resets state") {
    RTCVAR_SET(test_int32_flag, 999);
    runtime::cvar::testing::ResetAllForTesting();
    CHECK(RTCVAR_GET(test_int32_flag) == 42);  // Back to default
  }
}

TEST_CASE("cvar TOML serialization", "[cvar]") {
  runtime::cvar::testing::ResetAllForTesting();

  RTCVAR_SET(test_int32_flag, 999);
  RTCVAR_SET(test_string_flag, "custom");

  auto toml = runtime::cvar::SerializeToTOML();

  // Should contain modified flags
  CHECK(toml.find("test_int32_flag = 999") != std::string::npos);
  CHECK(toml.find("test_string_flag = \"custom\"") != std::string::npos);

  // Should not contain flags at default
  CHECK(toml.find("test_bool_flag") == std::string::npos);
}

TEST_CASE("cvar metadata integration test", "[cvar][integration]") {
  runtime::cvar::testing::ResetAllForTesting();

  SECTION("Full metadata workflow") {
    // 1. Verify metadata is queryable
    auto* info = runtime::cvar::GetFlagInfo("test_ranged_flag");
    REQUIRE(info != nullptr);
    CHECK(info->constraints.min.value_or(0) == 1);
    CHECK(info->constraints.max.value_or(0) == 10);

    // 2. Verify validation works (set to valid non-default value, then invalid)
    CHECK(runtime::cvar::SetFlagByName("test_ranged_flag", "7"));
    CHECK_FALSE(runtime::cvar::SetFlagByName("test_ranged_flag", "100"));

    // 3. Verify change tracking (value 7 is different from default 5)
    CHECK(runtime::cvar::HasNonDefaultValue("test_ranged_flag"));

    // 4. Verify reset works
    runtime::cvar::ResetToDefault("test_ranged_flag");
    CHECK_FALSE(runtime::cvar::HasNonDefaultValue("test_ranged_flag"));
  }
}

// Additional test cvars for extended coverage
RTCVAR_DEFINE_INT64(test_int64_flag, 1000000000LL, "Test", "Test int64 flag");
RTCVAR_DEFINE_UINT32(test_uint32_flag, 42u, "Test", "Test uint32 flag");
RTCVAR_DEFINE_UINT64(test_uint64_flag, 999999999999ULL, "Test", "Test uint64 flag");
RTCVAR_DEFINE_STRING(test_validated_flag, "valid", "Test", "Custom validated flag")
    .validator([](std::string_view v) { return v.size() >= 3; });
RTCVAR_DEFINE_BOOL(test_debug_flag, false, "Test", "Debug-only flag").debug_only();
RTCVAR_DEFINE_STRING(test_category_flag, "value", "TestCategory", "For category filter test");

TEST_CASE("cvar INT64/UINT32/UINT64 types", "[cvar]") {
  SECTION("INT64 get/set") {
    RTCVAR_SET(test_int64_flag, 9876543210LL);
    CHECK(RTCVAR_GET(test_int64_flag) == 9876543210LL);

    REQUIRE(runtime::cvar::SetFlagByName("test_int64_flag", "-123456789"));
    CHECK(RTCVAR_GET(test_int64_flag) == -123456789LL);
  }

  SECTION("UINT32 get/set") {
    RTCVAR_SET(test_uint32_flag, 4000000000u);
    CHECK(RTCVAR_GET(test_uint32_flag) == 4000000000u);

    REQUIRE(runtime::cvar::SetFlagByName("test_uint32_flag", "123"));
    CHECK(RTCVAR_GET(test_uint32_flag) == 123u);
  }

  SECTION("UINT64 get/set") {
    RTCVAR_SET(test_uint64_flag, 18446744073709551000ULL);
    CHECK(RTCVAR_GET(test_uint64_flag) == 18446744073709551000ULL);

    REQUIRE(runtime::cvar::SetFlagByName("test_uint64_flag", "999"));
    CHECK(RTCVAR_GET(test_uint64_flag) == 999ULL);
  }
}

TEST_CASE("cvar custom validator", "[cvar]") {
  SECTION("Valid value passes") {
    REQUIRE(runtime::cvar::SetFlagByName("test_validated_flag", "abc"));
    CHECK(RTCVAR_GET(test_validated_flag) == "abc");

    REQUIRE(runtime::cvar::SetFlagByName("test_validated_flag", "long_string"));
    CHECK(RTCVAR_GET(test_validated_flag) == "long_string");
  }

  SECTION("Invalid value fails") {
    RTCVAR_SET(test_validated_flag, "valid");

    // Too short (less than 3 chars)
    CHECK_FALSE(runtime::cvar::SetFlagByName("test_validated_flag", "ab"));
    CHECK(RTCVAR_GET(test_validated_flag) == "valid");  // Unchanged

    CHECK_FALSE(runtime::cvar::SetFlagByName("test_validated_flag", "x"));
    CHECK(RTCVAR_GET(test_validated_flag) == "valid");  // Unchanged
  }
}

TEST_CASE("cvar debug_only flag", "[cvar]") {
  auto* info = runtime::cvar::GetFlagInfo("test_debug_flag");
  REQUIRE(info != nullptr);
  CHECK(info->is_debug_only == true);

  // Non-debug flag should have is_debug_only = false
  auto* non_debug = runtime::cvar::GetFlagInfo("test_bool_flag");
  REQUIRE(non_debug != nullptr);
  CHECK(non_debug->is_debug_only == false);
}

TEST_CASE("cvar ScopedLifecycleOverride", "[cvar]") {
  runtime::cvar::testing::ResetAllForTesting();

  // Finalize to lock init-only flags
  runtime::cvar::FinalizeInit();
  CHECK(runtime::cvar::IsFinalized());

  SECTION("Init-only blocked after finalization") {
    CHECK_FALSE(runtime::cvar::SetFlagByName("test_init_only_flag", "blocked"));
  }

  SECTION("ScopedLifecycleOverride allows modification") {
    {
      runtime::cvar::testing::ScopedLifecycleOverride override;
      REQUIRE(runtime::cvar::SetFlagByName("test_init_only_flag", "overridden"));
      CHECK(RTCVAR_GET(test_init_only_flag) == "overridden");
    }
    // After scope, should be blocked again
    CHECK_FALSE(runtime::cvar::SetFlagByName("test_init_only_flag", "blocked_again"));
  }

  runtime::cvar::testing::ResetAllForTesting();
}

TEST_CASE("cvar ResetAllToDefaults", "[cvar]") {
  // Modify several flags
  RTCVAR_SET(test_bool_flag, true);
  RTCVAR_SET(test_int32_flag, 999);
  RTCVAR_SET(test_string_flag, "modified");

  CHECK(RTCVAR_GET(test_bool_flag) == true);
  CHECK(RTCVAR_GET(test_int32_flag) == 999);
  CHECK(RTCVAR_GET(test_string_flag) == "modified");

  runtime::cvar::ResetAllToDefaults();

  CHECK(RTCVAR_GET(test_bool_flag) == false);
  CHECK(RTCVAR_GET(test_int32_flag) == 42);
  CHECK(RTCVAR_GET(test_string_flag) == "default");
}

TEST_CASE("cvar SerializeToTOML with category filter", "[cvar]") {
  runtime::cvar::testing::ResetAllForTesting();

  // Modify flags in different categories
  RTCVAR_SET(test_int32_flag, 123);           // Category: Test
  RTCVAR_SET(test_category_flag, "changed");  // Category: TestCategory

  SECTION("Filter by category returns only that category") {
    auto test_toml = runtime::cvar::SerializeToTOML("Test");
    auto category_toml = runtime::cvar::SerializeToTOML("TestCategory");

    CHECK(test_toml.find("test_int32_flag") != std::string::npos);
    CHECK(test_toml.find("test_category_flag") == std::string::npos);

    CHECK(category_toml.find("test_category_flag") != std::string::npos);
    CHECK(category_toml.find("test_int32_flag") == std::string::npos);
  }
}

TEST_CASE("cvar SaveConfig", "[cvar]") {
  runtime::cvar::testing::ResetAllForTesting();

  auto temp_dir = std::filesystem::temp_directory_path();
  auto save_path = temp_dir / "test_save_config.toml";

  // Clean up any existing file
  std::filesystem::remove(save_path);

  SECTION("SaveConfig writes modified flags to file") {
    RTCVAR_SET(test_int32_flag, 777);
    RTCVAR_SET(test_string_flag, "saved_value");

    runtime::cvar::SaveConfig(save_path);

    // Verify file exists and contains expected content
    REQUIRE(std::filesystem::exists(save_path));

    std::string content;
    {
      std::ifstream file(save_path);
      content =
          std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    }

    CHECK(content.find("test_int32_flag = 777") != std::string::npos);
    // The atomic writer serializes through toml++, which emits literal strings.
    CHECK((content.find("test_string_flag = \"saved_value\"") != std::string::npos ||
           content.find("test_string_flag = 'saved_value'") != std::string::npos));

    std::filesystem::remove(save_path);
  }

  SECTION("SaveConfig with no modifications creates no file or empty") {
    runtime::cvar::testing::ResetAllForTesting();
    runtime::cvar::SaveConfig(save_path);
    // Either file doesn't exist or is minimal (just header comment)
  }
}

TEST_CASE("cvar ApplyEnvironment", "[cvar]") {
  runtime::cvar::testing::ResetAllForTesting();

  // Note: This test modifies the environment, which may affect other tests
  // In practice, environment application happens once at startup

  SECTION("Environment variables are applied with RT_ prefix") {
// Set environment variable
#ifdef _WIN32
    _putenv_s("RT_TEST_INT32_FLAG", "12345");
#else
    setenv("RT_TEST_INT32_FLAG", "12345", 1);
#endif

    runtime::cvar::ApplyEnvironment();

    CHECK(RTCVAR_GET(test_int32_flag) == 12345);

// Clean up
#ifdef _WIN32
    _putenv_s("RT_TEST_INT32_FLAG", "");
#else
    unsetenv("RT_TEST_INT32_FLAG");
#endif
  }
}

TEST_CASE("cvar InvokeCommand dispatches commands", "[cvar]") {
  SECTION("no-arg command is invoked") {
    g_noarg_cmd_calls = 0;
    REQUIRE(runtime::cvar::InvokeCommand("test_noarg_cmd", ""));
    CHECK(g_noarg_cmd_calls == 1);
  }
  SECTION("arg command receives its arguments") {
    g_args_cmd_received.clear();
    REQUIRE(runtime::cvar::InvokeCommand("test_args_cmd", "hello world"));
    CHECK(g_args_cmd_received == "hello world");
  }
  SECTION("non-command name returns false") {
    CHECK_FALSE(runtime::cvar::InvokeCommand("test_bool_flag", "x"));
  }
  SECTION("missing name returns false") {
    CHECK_FALSE(runtime::cvar::InvokeCommand("does_not_exist", ""));
  }
}
