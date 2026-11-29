#ifndef RFID_HW_H
#define RFID_HW_H

// Which RFID reader drivers this build carries. Kept free of other includes so
// app_config.cpp can gate the rfid_type option on it.

#if defined(ENABLE_PN532) || defined(ENABLE_RC522) || defined(ENABLE_CLRC663)
#define RFID_HAS_READER 1
#endif

// More than one driver: the hardware is picked at runtime from config
// rfid_type ("auto" = detect), see rfid_select.h. A single-driver build keeps
// the compile-time choice and has no rfid_type option.
#if (defined(ENABLE_PN532) + defined(ENABLE_RC522) + defined(ENABLE_CLRC663)) > 1
#define RFID_MULTI_READER 1
#endif

#endif
