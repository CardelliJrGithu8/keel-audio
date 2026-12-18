# devices: the Edge-ring device layer (docs/DEVICES.md). Backends that need only OS APIs live
# under src/<platform>/ (WASAPI and WinMM on Windows); backends that need a vendor SDK (ASIO)
# will be separate optional modules.
keel_add_module(devices DIR "${KEEL_ROOT}/devices/core" DEPENDS base rt audio WINDOWS_LIBS ole32 winmm)
