package com.elish618.facesvc;

import android.content.AttributionSource;
import android.os.Binder;
import android.os.Bundle;
import android.os.IBinder;
import android.os.Parcel;
import android.os.Parcelable;
import android.system.Os;
import android.util.Log;

import java.lang.reflect.Method;

/**
 * MIUI "miui.face.FaceService" 与 "receiver.FaceService" Binder 协议常量、回调封装与 Settings.Secure 同步工具。
 */
final class FaceProtocol {
    static final String TAG = "elish618_facesvc";

    static final String SERVICE_NAME = "miui.face.FaceService";
    static final String SERVICE_DESCRIPTOR = "miui.face.FaceService";
    static final String RECEIVER_DESCRIPTOR = "receiver.FaceService";

    /* 入站事务码 (MiuiBinderTransaction.IMiuiFaceManager) */
    static final int CODE_PRE_INIT_AUTHEN = 2;
    static final int CODE_AUTHENTICATE = 3;
    static final int CODE_CANCEL_AUTHENTICATE = 4;
    static final int CODE_ENROLL = 5;
    static final int CODE_CANCEL_ENROLL = 6;
    static final int CODE_REMOVE = 7;
    static final int CODE_RENAME = 8;
    static final int CODE_GET_ENROLLED_FACE_LIST = 9;
    static final int CODE_PRE_ENROLL = 10;
    static final int CODE_POST_ENROLL = 11;
    static final int CODE_HAS_ENROLLED_FACES = 12;
    static final int CODE_GET_AUTHENTICATOR_ID = 14;
    static final int CODE_RESET_TIMEOUT = 15;
    static final int CODE_ADD_LOCKOUT_RESET_CALLBACK = 16;
    static final int CODE_GET_VENDOR_INFO = 17;
    static final int CODE_EXT_CMD = 101;

    /* 出站回调事务码 */
    static final int RECEIVER_ON_ENROLL_RESULT = 201;
    static final int RECEIVER_ON_ACQUIRED = 202;
    static final int RECEIVER_ON_AUTH_SUCCEEDED = 203;
    static final int RECEIVER_ON_AUTH_FAILED = 204;
    static final int RECEIVER_ON_ERROR = 205;
    static final int RECEIVER_ON_REMOVED = 206;
    static final int RECEIVER_ON_PRE_INIT = 207;
    static final int RECEIVER_ON_LOCKOUT_RESET = 261;

    /* 错误码与状态提示码 */
    static final int FACE_ERROR_HW_UNAVAILABLE = 1;
    static final int FACE_ERROR_TIMEOUT = 3;
    static final int FACE_ERROR_CANCELED = 5;
    static final int FACE_ERROR_LOCKOUT = 7;

    static final int ACQUIRED_BAD_QUALITY = 4;
    static final int ACQUIRED_NOT_FOUND = 5;
    static final int ACQUIRED_TOO_SMALL = 6;
    static final int ACQUIRED_TOO_LARGE = 7;
    static final int ACQUIRED_OFFSET_LEFT = 8;
    static final int ACQUIRED_OFFSET_TOP = 9;
    static final int ACQUIRED_OFFSET_RIGHT = 10;
    static final int ACQUIRED_OFFSET_BOTTOM = 11;
    static final int ACQUIRED_COMPARE_FAIL = 12;
    static final int ACQUIRED_STEP_NEXT = 19;
    static final int ACQUIRED_BLURRY = 20;
    static final int ACQUIRED_MULTI_FACES = 27;
    static final int ACQUIRED_TOO_DARK = 30;
    static final int ACQUIRED_TOO_BRIGHT = 31;
    static final int ACQUIRED_REACH_LIMIT = 35;
    static final int ACQUIRED_NOT_SAME_PERSON = 36;
    static final int ACQUIRED_CAMERA_FAIL = 1000;
    static final int ACQUIRED_CAMERA_OK = 1001;

    /* extCmd 命令字 */
    static final int CMD_ENROLL_RESUME = 0;
    static final int CMD_ENROLL_RESET = 1;
    static final int CMD_ENROLL_STOP = 2;

    /* Settings.Secure 键名 */
    static final String SECURE_HAS_FEATURE = "face_unlock_has_feature";
    static final String SECURE_VALID_FEATURE = "face_unlock_valid_feature";
    static final String SECURE_BIOMETRIC_CHANGE = "biometric_change";

    private static final IBinder sProviderToken = new Binder();
    private static Object sSettingsProvider;
    private static Method sProviderCallMethod;

    private FaceProtocol() {
    }

    /**
     * 通过 IActivityManager.getContentProviderExternal("settings", ...) 直接写入 Settings.Secure，
     * 解决独立 app_process 守护进程无注册 IApplicationThread 时 ContentResolver 抛 SecurityException 的问题。
     */
    static synchronized boolean putSecureIntUser0(String key, int val) {
        try {
            if (sSettingsProvider == null || sProviderCallMethod == null) {
                Class<?> amCls = Class.forName("android.app.ActivityManager");
                Object iam = amCls.getMethod("getService").invoke(null);
                if (iam == null) {
                    return false;
                }
                Method getExt = iam.getClass().getMethod(
                        "getContentProviderExternal", String.class, int.class, IBinder.class, String.class);
                Object holder = getExt.invoke(iam, "settings", 0, sProviderToken, "*facesvc*");
                if (holder != null) {
                    sSettingsProvider = holder.getClass().getField("provider").get(holder);
                    if (sSettingsProvider != null) {
                        sProviderCallMethod = sSettingsProvider.getClass().getMethod(
                                "call", AttributionSource.class, String.class,
                                String.class, String.class, Bundle.class);
                    }
                }
            }
            if (sSettingsProvider != null && sProviderCallMethod != null) {
                AttributionSource attr = new AttributionSource.Builder(Os.getuid())
                        .setPackageName("android")
                        .build();
                Bundle extras = new Bundle();
                extras.putString("value", String.valueOf(val));
                extras.putInt("_user", 0);
                sProviderCallMethod.invoke(sSettingsProvider, attr, "settings", "PUT_secure", key, extras);
                return true;
            }
        } catch (Throwable t) {
            sSettingsProvider = null;
            Throwable root = (t.getCause() != null) ? t.getCause() : t;
            Log.w(TAG, "putSecureIntUser0(" + key + "=" + val + ") failed: " + root);
        }
        return false;
    }

    static void sendPreInit(IBinder receiver, int status) {
        if (receiver == null) return;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(RECEIVER_DESCRIPTOR);
            data.writeInt(status);
            receiver.transact(RECEIVER_ON_PRE_INIT, data, reply, 0);
            reply.readException();
        } catch (Throwable t) {
            Log.w(TAG, "sendPreInit failed: " + t.getMessage());
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    static void sendEnrollResult(IBinder receiver, int faceId, int groupId, int remaining) {
        if (receiver == null) return;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(RECEIVER_DESCRIPTOR);
            data.writeLong(0L);
            data.writeInt(faceId);
            data.writeInt(groupId);
            data.writeInt(remaining);
            receiver.transact(RECEIVER_ON_ENROLL_RESULT, data, reply, 0);
            reply.readException();
        } catch (Throwable t) {
            Log.w(TAG, "sendEnrollResult failed: " + t.getMessage());
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    static void sendAcquired(IBinder receiver, int acquiredInfo, int vendorCode) {
        if (receiver == null) return;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(RECEIVER_DESCRIPTOR);
            data.writeLong(0L);
            data.writeInt(acquiredInfo);
            data.writeInt(vendorCode);
            receiver.transact(RECEIVER_ON_ACQUIRED, data, reply, 0);
            reply.readException();
        } catch (Throwable t) {
            Log.w(TAG, "sendAcquired(" + acquiredInfo + ") failed: " + t.getMessage());
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    static void sendAuthSucceeded(IBinder receiver, Parcelable face, int userId) {
        if (receiver == null) return;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(RECEIVER_DESCRIPTOR);
            data.writeLong(0L);
            if (face != null) {
                data.writeInt(1);
                face.writeToParcel(data, 0);
            } else {
                data.writeInt(0);
            }
            data.writeInt(userId);
            receiver.transact(RECEIVER_ON_AUTH_SUCCEEDED, data, reply, 0);
            reply.readException();
        } catch (Throwable t) {
            Log.w(TAG, "sendAuthSucceeded failed: " + t.getMessage());
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    static void sendAuthFailed(IBinder receiver) {
        if (receiver == null) return;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(RECEIVER_DESCRIPTOR);
            data.writeLong(0L);
            receiver.transact(RECEIVER_ON_AUTH_FAILED, data, reply, 0);
            reply.readException();
        } catch (Throwable t) {
            Log.w(TAG, "sendAuthFailed failed: " + t.getMessage());
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    static void sendError(IBinder receiver, int error, int vendorCode) {
        if (receiver == null) return;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(RECEIVER_DESCRIPTOR);
            data.writeLong(0L);
            data.writeInt(error);
            data.writeInt(vendorCode);
            receiver.transact(RECEIVER_ON_ERROR, data, reply, 0);
            reply.readException();
        } catch (Throwable t) {
            Log.w(TAG, "sendError(" + error + ") failed: " + t.getMessage());
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    static void sendRemoved(IBinder receiver, int faceId, int groupId, int remaining) {
        if (receiver == null) return;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(RECEIVER_DESCRIPTOR);
            data.writeLong(0L);
            data.writeInt(faceId);
            data.writeInt(groupId);
            data.writeInt(remaining);
            receiver.transact(RECEIVER_ON_REMOVED, data, reply, 0);
            reply.readException();
        } catch (Throwable t) {
            Log.w(TAG, "sendRemoved failed: " + t.getMessage());
        } finally {
            data.recycle();
            reply.recycle();
        }
    }

    static void sendLockoutReset(IBinder receiver) {
        if (receiver == null) return;
        Parcel data = Parcel.obtain();
        Parcel reply = Parcel.obtain();
        try {
            data.writeInterfaceToken(RECEIVER_DESCRIPTOR);
            data.writeInt(0);
            receiver.transact(RECEIVER_ON_LOCKOUT_RESET, data, reply, 0);
            reply.readException();
        } catch (Throwable ignored) {
        } finally {
            data.recycle();
            reply.recycle();
        }
    }
}
