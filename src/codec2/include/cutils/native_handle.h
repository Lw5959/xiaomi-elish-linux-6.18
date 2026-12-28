#pragma once
typedef struct native_handle {
    int version;
    int numFds;
    int numInts;
    int data[0];
} native_handle_t;
typedef const native_handle_t* buffer_handle_t;
#ifdef __cplusplus
extern "C" {
#endif
native_handle_t* native_handle_create(int numFds, int numInts);
int native_handle_close(const native_handle_t* h);
int native_handle_delete(native_handle_t* h);
native_handle_t* native_handle_clone(const native_handle_t* handle);
#ifdef __cplusplus
}
#endif
