// dash 2.0.17559.0 - application de cette version : tout le comportement est dans xenondash::DashAppBase.

#pragma once

#include "dash_app_base.h"

class DashApp : public xenondash::DashAppBase {
 public:
  using xenondash::DashAppBase::DashAppBase;

  static std::unique_ptr<runtime::ui::WindowedApp> Create(runtime::ui::WindowedAppContext& ctx) {
    return std::unique_ptr<DashApp>(new DashApp(ctx, "dash", PPCImageConfig, "dash.xex"));
  }
};
