// Client half of the elevated input forwarding feature (see input_forward.cpp).
#pragma once

// Idempotent. Only does anything inside vrdashboard.exe, and must be called from
// a CreateDXGIFactory* entry point (never from DllMain: it registers a DLL load
// notification and spawns the sender thread).
void InputForwardInitialize();
