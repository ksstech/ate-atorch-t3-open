/*
 * ATORCH T3 Open Firmware — Meter Model Selection
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * The build targets the T3 unless T3_MODEL_XT369P is defined (MODEL=XT369P scripts/build_f1.sh).
 * XT369P values come from disassembling its stock V2.0.3 firmware; voltage, current direction and
 * a 1 A load were checked on one meter. The host scripts recognise a build by the
 * "ATORCH,<model>," text of its *IDN? reply.
 */
#ifndef T3_MODEL_H
#define T3_MODEL_H

#ifdef T3_MODEL_XT369P

#define T3_MODEL_NAME           "XT369P"
#define T3_MODEL_SHORT          "XT"
#define T3_BLE_NAME             "XT_MTR"
#define T3_MODEL_VBUS_LSB_V     0.0026042f  /* ~2.083:1 divider * 1.25 mV/LSB, ~85.3 V full scale */
#define T3_MODEL_IBUS_LSB_A     0.0016688f  /* 2.5 uV/LSB / ~1.5 mOhm, ~54.7 A full scale */
#define T3_MODEL_DEADBAND_UA    2000U       /* stock hides readings below 2 mA (~1.2 LSB) */
#define T3_MODEL_HAS_USB_DATA   0           /* no D+/D- inputs; a port C pin is a model strap */
#define T3_MODEL_BARO_SETS_DIR  0           /* stock ignores the barometer type for direction */
#define T3_MODEL_I_REVERSED     1U          /* stock always reads the shunt like a BMP280 T3 */
/* The accelerometer sits turned over about its Y axis: stock negates X; Z follows from the geometry */
#define T3_MODEL_ACC_XZ_SIGN    (-1)

#else

#define T3_MODEL_NAME           "T3"
#define T3_MODEL_SHORT          "T3"
#define T3_BLE_NAME             "T3_MTR"
#define T3_MODEL_VBUS_LSB_V     0.0016123f  /* ~1.29:1 divider * 1.25 mV/LSB */
#define T3_MODEL_IBUS_LSB_A     0.0005f     /* 2.5 uV/LSB / 5 mOhm = 0.5 mA/LSB */
#define T3_MODEL_DEADBAND_UA    1000U
#define T3_MODEL_HAS_USB_DATA   1
#define T3_MODEL_BARO_SETS_DIR  1
#define T3_MODEL_I_REVERSED     0U          /* unless a BMP280 is found */
#define T3_MODEL_ACC_XZ_SIGN    1

#endif

#endif /* T3_MODEL_H */
