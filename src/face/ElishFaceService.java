package com.elish618.facesvc;

import android.content.Context;
import android.graphics.RectF;
import android.os.Binder;
import android.os.IBinder;
import android.os.Looper;
import android.os.Parcel;
import android.os.Parcelable;
import android.os.RemoteException;
import android.system.Os;
import android.util.Log;
import android.view.Surface;

import java.lang.reflect.Method;
import java.util.List;

/**
 * 小米平板 5 Pro (elish) HyperOS 4 + Linux 6.18.32 原生 2D 人脸解锁 Binder 入口服务。
 */
public final class ElishFaceService extends Binder {
    private final FaceTemplateStore mStore;
    private final FaceSessionController mController;

    public static void main(String[] args) {
        try {
            if (Os.getuid() == 0) {
                try {
                    Object libcoreOs = Class.forName("libcore.io.Libcore").getField("os").get(null);
                    Method setgroups = libcoreOs.getClass().getMethod("setgroups", int[].class);
                    setgroups.invoke(libcoreOs, (Object) new int[]{1000, 1003, 1004, 1006});
                } catch (Throwable ignored) {
                }
                Os.setgid(1000);
                Os.setuid(1000);
            }
        } catch (Throwable t) {
            Log.w(FaceProtocol.TAG, "UID switch warning: " + t.getMessage());
        }

        Log.i(FaceProtocol.TAG, "Starting ElishFaceService uid=" + Os.getuid());
        Looper.prepareMainLooper();
        try {
            Class<?> atClass = Class.forName("android.app.ActivityThread");
            Object at = atClass.getMethod("systemMain").invoke(null);
            Context sysCtx = (Context) atClass.getMethod("getSystemContext").invoke(at);

            ElishFaceService svc = new ElishFaceService(sysCtx);
            Class<?> smClass = Class.forName("android.os.ServiceManager");
            smClass.getMethod("addService", String.class, IBinder.class)
                    .invoke(null, FaceProtocol.SERVICE_NAME, svc);
            Log.i(FaceProtocol.TAG, "Registered Binder service: " + FaceProtocol.SERVICE_NAME);
        } catch (Throwable t) {
            Log.e(FaceProtocol.TAG, "Fatal error starting ElishFaceService", t);
            System.exit(1);
            return;
        }
        Looper.loop();
    }

    private ElishFaceService(Context context) {
        Context appCtx = context;
        try {
            appCtx = context.createPackageContext("com.android.settings", 0);
        } catch (Throwable ignored) {
        }
        mStore = new FaceTemplateStore();
        mStore.loadFromDisk();
        mController = new FaceSessionController(appCtx, mStore);
        scheduleSettingsSync(0);
    }

    private void scheduleSettingsSync(final int attempt) {
        if (mStore.syncSettings() || attempt >= 15) {
            return;
        }
        new android.os.Handler(Looper.getMainLooper()).postDelayed(
                () -> scheduleSettingsSync(attempt + 1), 1500L);
    }

    @Override
    protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) throws RemoteException {
        if (code == INTERFACE_TRANSACTION) {
            if (reply != null) reply.writeString(FaceProtocol.SERVICE_DESCRIPTOR);
            return true;
        }
        switch (code) {
            case FaceProtocol.CODE_PRE_INIT_AUTHEN: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                data.readStrongBinder();
                data.readString();
                IBinder receiver = data.readStrongBinder();
                if (reply != null) reply.writeNoException();
                mController.postPreInit(receiver);
                return true;
            }
            case FaceProtocol.CODE_AUTHENTICATE: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                data.readStrongBinder();
                data.readLong();
                int userId = data.readInt();
                IBinder receiver = data.readStrongBinder();
                data.readInt();
                String pkg = data.readString();
                int timeoutMs = data.readInt();
                if (reply != null) {
                    reply.writeNoException();
                    reply.writeInt(0);
                }
                mController.postStartAuth(userId, receiver, pkg, timeoutMs);
                return true;
            }
            case FaceProtocol.CODE_CANCEL_AUTHENTICATE: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                data.readStrongBinder();
                String pkg = data.readString();
                if (reply != null) reply.writeNoException();
                mController.postCancelAuth(pkg);
                return true;
            }
            case FaceProtocol.CODE_ENROLL: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                data.readStrongBinder();
                data.createByteArray();
                int groupId = data.readInt();
                IBinder receiver = data.readStrongBinder();
                data.readInt();
                String pkg = data.readString();
                Surface surface = (data.readInt() != 0) ? Surface.CREATOR.createFromParcel(data) : null;
                if (data.readInt() != 0) RectF.CREATOR.createFromParcel(data);
                if (data.readInt() != 0) RectF.CREATOR.createFromParcel(data);
                int enrollStep = data.readInt();
                int timeoutMs = data.readInt();
                if (reply != null) reply.writeNoException();
                mController.postStartEnroll(groupId, receiver, pkg, surface, enrollStep, timeoutMs);
                return true;
            }
            case FaceProtocol.CODE_CANCEL_ENROLL: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                if (data.dataAvail() > 0) data.readStrongBinder();
                if (reply != null) {
                    reply.writeNoException();
                    reply.writeInt(0);
                }
                mController.postCancelEnroll();
                return true;
            }
            case FaceProtocol.CODE_REMOVE: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                data.readStrongBinder();
                int faceId = data.readInt();
                int groupId = data.readInt();
                data.readInt();
                IBinder receiver = data.readStrongBinder();
                if (reply != null) reply.writeNoException();
                mController.postRemove(faceId, groupId, receiver);
                return true;
            }
            case FaceProtocol.CODE_RENAME: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                int faceId = data.readInt();
                data.readInt();
                String name = data.readString();
                mStore.rename(faceId, name);
                if (reply != null) reply.writeNoException();
                return true;
            }
            case FaceProtocol.CODE_GET_ENROLLED_FACE_LIST: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                data.readInt();
                data.readString();
                List<Parcelable> list = mStore.buildParcelableFaceList();
                if (reply != null) {
                    reply.writeNoException();
                    reply.writeTypedList(list);
                }
                return true;
            }
            case FaceProtocol.CODE_PRE_ENROLL: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                if (reply != null) {
                    reply.writeNoException();
                    reply.writeLong(mStore.nextChallenge());
                }
                return true;
            }
            case FaceProtocol.CODE_POST_ENROLL:
            case FaceProtocol.CODE_GET_VENDOR_INFO: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                if (reply != null) {
                    reply.writeNoException();
                    reply.writeInt(code == FaceProtocol.CODE_POST_ENROLL ? 0 : 1);
                }
                return true;
            }
            case FaceProtocol.CODE_HAS_ENROLLED_FACES: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                if (reply != null) {
                    reply.writeNoException();
                    reply.writeInt(mStore.count());
                }
                return true;
            }
            case FaceProtocol.CODE_GET_AUTHENTICATOR_ID: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                if (reply != null) {
                    reply.writeNoException();
                    reply.writeLong(mStore.latestAuthenticatorId());
                }
                return true;
            }
            case FaceProtocol.CODE_RESET_TIMEOUT: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                if (reply != null) reply.writeNoException();
                mController.postResetLockout();
                return true;
            }
            case FaceProtocol.CODE_ADD_LOCKOUT_RESET_CALLBACK: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                mController.addLockoutCallback(data.readStrongBinder());
                if (reply != null) reply.writeNoException();
                return true;
            }
            case FaceProtocol.CODE_EXT_CMD: {
                data.enforceInterface(FaceProtocol.SERVICE_DESCRIPTOR);
                data.readStrongBinder();
                data.readStrongBinder();
                int cmd = data.readInt();
                int param = data.readInt();
                data.readString();
                if (reply != null) {
                    reply.writeNoException();
                    reply.writeInt(0);
                }
                mController.postExtCmd(cmd, param);
                return true;
            }
            default:
                return super.onTransact(code, data, reply, flags);
        }
    }
}
