/*
 * Copyright (c) Atmosphère-NX
 * Adapted for OunceVault (Switch 2 / libounce graceful setsys fallback).
 */
#include <haze.hpp>
#include <cstring>

namespace haze {

    namespace {

        constinit SetSysSerialNumber g_serial_number = {};
        constinit SetSysFirmwareVersion g_firmware_version = {};

    }

    Result LoadDeviceProperties() {
        std::strcpy(g_serial_number.number, "OUNCEVAULT-SW2");
        std::strcpy(g_firmware_version.display_version, "23.0.1");

        if (R_SUCCEEDED(setsysInitialize())) {
            ON_SCOPE_EXIT { setsysExit(); };

            SetSysSerialNumber sn = {};
            if (R_SUCCEEDED(setsysGetSerialNumber(std::addressof(sn))) && sn.number[0] != '\0') {
                g_serial_number = sn;
            }
            SetSysFirmwareVersion fv = {};
            if (R_SUCCEEDED(setsysGetFirmwareVersion(std::addressof(fv))) && fv.display_version[0] != '\0') {
                g_firmware_version = fv;
            }
        }

        R_SUCCEED();
    }

    const char *GetSerialNumber() {
        return g_serial_number.number;
    }

    const char *GetFirmwareVersion() {
        return g_firmware_version.display_version;
    }

}
