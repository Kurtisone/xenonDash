// Suivi complet du NUI au menu (DASH_KINECT_FULL=1, diagnostic).
//
// sub_92171EE8 initialise le NUI par sub_92177218(objet, 1, 1, léger, ...) : léger = 1 (moteur léger de dashnui, drapeaux 40000332)
// sur toute console du commerce ; 0 (suivi complet, 4000011B) seulement en premier usage (OOBE) ou sur borne de démonstration
// (XboxHardwareInfo.Flags 0x1000 + lecture I2C SMC, qui charge aussi Dash.Kiosk.lex : docs/kinect_skeleton.md). Ce crochet force 0 sans
// le bit de borne. sub_92177218 n'a qu'un appelant (sub_92171EE8).

#include <cstdint>
#include <cstdlib>

#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/func.h>

extern "C" void __imp__sub_92177218(PPCContext& __restrict, uint8_t*);

extern "C" void sub_92177218(PPCContext& __restrict ctx, uint8_t* base) {
  static const bool on = [] {
    const char* e = std::getenv("DASH_KINECT_FULL");
    return e && e[0] == '1';
  }();
  if (on && ctx.r6.u32 != 0) {
    RTLOG_INFO("[nui] DASH_KINECT_FULL=1 : NUI initialisé en suivi complet (léger {} -> 0)", ctx.r6.u32);
    ctx.r6.u64 = 0;
  }
  __imp__sub_92177218(ctx, base);
}
