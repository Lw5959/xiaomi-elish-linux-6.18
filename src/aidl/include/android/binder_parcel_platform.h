#pragma once
#include <android/binder_parcel.h>
#ifndef FLAG_CLEAR_BUF
#define FLAG_CLEAR_BUF 0x20
#endif
#ifdef __cplusplus
extern "C" {
#endif
void AParcel_markSensitive(const AParcel* parcel);
#ifdef __cplusplus
}
#endif
