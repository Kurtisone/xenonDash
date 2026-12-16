// xenondash common - périphériques USB de stockage de l'hôte (kernel_usbmass.cpp).
#pragma once

#include <cstdint>
#include <string_view>

namespace dash::usbmass {

// Corps d'objet invité de \Device\MassN s'il est monté (ObReferenceObjectByName), sinon 0. Insensible à la casse.
uint32_t DeviceBody(uint8_t* base, std::string_view name);

}  // namespace dash::usbmass
