#pragma once
#include <android/binder_ibinder.h>
#ifdef __cplusplus
extern "C" {
#endif
void AIBinder_markVintfStability(AIBinder* binder);
void AIBinder_markSystemStability(AIBinder* binder);
#ifdef __cplusplus
}
#endif
