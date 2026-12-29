// xenondash common - périphériques USB de stockage de l'hôte (kernel_usbmass.cpp).
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace dash::usbmass {

// Corps d'objet invité de \Device\MassN s'il est monté (ObReferenceObjectByName), sinon 0. Insensible à la casse.
uint32_t DeviceBody(uint8_t* base, std::string_view name);

// Points de montage des supports amovibles de l'hôte (vide si DASH_USB=0).
std::vector<std::string> HostDirs();

}  // namespace dash::usbmass
