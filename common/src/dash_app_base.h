// xenondash common - classe de base des applications Dashboard (une par version).
//
// Regroupe ce qui ne dépend pas de la version : montage de la flash (\SystemRoot), interfaces XAM
// ImGui de remplacement, profil, disposition clavier, audio silencieux optionnel.
// Chaque version dérive de DashAppBase en donnant le nom du XEX et sa configuration d'image PPC.

#pragma once

#include <string>
#include <string_view>
#include <utility>

#include <runtime/rt_app.h>

namespace xenondash {

class DashAppBase : public runtime::RuntimeApp {
 public:
  // app_name : nom du projet Runtime ; xex_name : exécutable du Dashboard sous game:\ (ex. "dash.xex").
  DashAppBase(runtime::ui::WindowedAppContext& ctx, std::string_view app_name,
              runtime::PPCImageInfo ppc_info, std::string xex_name)
      : runtime::RuntimeApp(ctx, app_name, ppc_info), xex_name_(std::move(xex_name)) {}

  // Titre de la fenêtre, sans l'étiquette du runtime (version et type de construction : au journal). Aussi pour les éditeurs.
  std::string GetWindowTitle() const override { return "XenonDash"; }

 protected:
  void OnPreSetup(runtime::RuntimeConfig& config) override;
  void OnLoadXexImage(std::string& xex_image) override;
  void OnPostSetup() override;

 private:
  std::string xex_name_;
};

}  // namespace xenondash
