package com.elish618.facesvc;

import android.content.Context;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.os.Parcelable;
import android.os.SystemClock;
import android.util.Log;
import android.view.Display;
import android.view.Surface;

import java.util.ArrayList;
import java.util.List;

/**
 * 人脸录入 (5 步环形动画) 与锁屏极速认证会话状态机（独立于 Binder 解包层）。
 */
final class FaceSessionController implements FaceCameraPipeline.Callback {
    private static final int MODE_IDLE = 0;
    private static final int MODE_ENROLL = 1;
    private static final int MODE_AUTH = 2;

    /* 多角度录入仅在完全非同一人 (<0.52) 时告警，允许自然微转头部采集多姿态样本 */
    private static final float ENROLL_MIN_BEST_SIM = 0.52f;
    private static final float AUTH_MATCH_THRESHOLD = 0.73f;
    private static final float AUTH_FAST_MATCH_THRESHOLD = 0.79f;

    private final DisplayManager mDisplayManager;
    private final FaceTemplateStore mStore;
    private final FaceBiometricEngine mEngine;
    private final FaceCameraPipeline mCamera;
    private final HandlerThread mWorkerThread;
    private final Handler mWorkerHandler;
    private final List<IBinder> mLockoutCallbacks = new ArrayList<>();

    private int mSessionMode = MODE_IDLE;
    private int mSessionSeq = 0;
    private IBinder mActiveReceiver;
    private int mActiveGroupId;
    private int mActiveUserId;
    private Surface mEnrollPreviewSurface;
    private int mTargetEnrollSteps = 5;
    private final List<float[]> mEnrollSamples = new ArrayList<>();
    private boolean mWaitingForResumeCmd;
    private long mWaitingResumeSinceMs;
    private boolean mEnrollPaused;
    private long mLastStepCaptureMs;
    private long mLastHintSentMs;
    private int mLastHintCode;
    private byte[] mPrevThumb16;

    private int mWarmupFrames;
    private int mAuthConsecutiveMatches;
    private int mAuthMatchedFaceId;
    private int mAuthRejectedFrames;
    private int mFailedAuthAttempts;

    FaceSessionController(Context appContext, FaceTemplateStore store) {
        mDisplayManager = appContext.getSystemService(DisplayManager.class);
        mStore = store;
        mEngine = new FaceBiometricEngine();
        mWorkerThread = new HandlerThread("elish_face_worker");
        mWorkerThread.start();
        mWorkerHandler = new Handler(mWorkerThread.getLooper());
        mCamera = new FaceCameraPipeline(appContext, mWorkerHandler, this);
    }

    void postPreInit(final IBinder receiver) {
        mWorkerHandler.post(() -> {
            mCamera.probeFrontCamera();
            FaceProtocol.sendPreInit(receiver, 1);
        });
    }

    void postStartEnroll(final int groupId, final IBinder receiver, final String pkg,
                         final Surface surface, final int enrollStep, final int timeoutMs) {
        mWorkerHandler.post(() -> startEnroll(groupId, receiver, pkg, surface, enrollStep, timeoutMs));
    }

    void postCancelEnroll() {
        mWorkerHandler.post(() -> {
            if (mSessionMode == MODE_ENROLL) stopSession(true);
        });
    }

    void postStartAuth(final int userId, final IBinder receiver, final String pkg, final int timeoutMs) {
        mWorkerHandler.post(() -> startAuth(userId, receiver, pkg, timeoutMs));
    }

    void postCancelAuth(final String pkg) {
        mWorkerHandler.post(() -> {
            if (mSessionMode != MODE_AUTH) return;
            IBinder r = mActiveReceiver;
            stopSession(true);
            FaceProtocol.sendError(r, FaceProtocol.FACE_ERROR_CANCELED, 0);
        });
    }

    void postRemove(final int faceId, final int groupId, final IBinder receiver) {
        mWorkerHandler.post(() -> {
            if (mSessionMode != MODE_IDLE) stopSession(true);
            mStore.remove(faceId);
            mFailedAuthAttempts = 0;
            FaceProtocol.sendRemoved(receiver, faceId, groupId, 0);
        });
    }

    void postExtCmd(final int cmd, final int param) {
        mWorkerHandler.post(() -> handleExtCmd(cmd, param));
    }

    void postResetLockout() {
        mWorkerHandler.post(() -> {
            mFailedAuthAttempts = 0;
            List<IBinder> cbs;
            synchronized (mLockoutCallbacks) {
                cbs = new ArrayList<>(mLockoutCallbacks);
            }
            for (IBinder cb : cbs) FaceProtocol.sendLockoutReset(cb);
        });
    }

    void addLockoutCallback(IBinder cb) {
        if (cb == null) return;
        synchronized (mLockoutCallbacks) {
            if (!mLockoutCallbacks.contains(cb)) mLockoutCallbacks.add(cb);
        }
    }

    private void startEnroll(int groupId, IBinder receiver, String pkg,
                             Surface surface, int enrollStep, int timeoutMs) {
        stopSession(false);
        if (mStore.count() >= FaceTemplateStore.MAX_ENROLLED_FACES) {
            if (surface != null) surface.release();
            FaceProtocol.sendAcquired(receiver, FaceProtocol.ACQUIRED_REACH_LIMIT, 0);
            return;
        }
        final int seq = ++mSessionSeq;
        mSessionMode = MODE_ENROLL;
        mActiveReceiver = receiver;
        mActiveGroupId = groupId;
        mEnrollPreviewSurface = surface;
        mTargetEnrollSteps = (enrollStep >= 3 && enrollStep <= 10) ? enrollStep : 5;
        mEnrollSamples.clear();
        mWaitingForResumeCmd = false;
        mEnrollPaused = false;
        mLastStepCaptureMs = 0L;
        mLastHintSentMs = 0L;
        mLastHintCode = 0;
        mPrevThumb16 = null;
        mWarmupFrames = 3;

        long limitMs = (timeoutMs >= 5000) ? timeoutMs : 60000L;
        mWorkerHandler.postDelayed(() -> {
            if (mSessionSeq == seq && mSessionMode == MODE_ENROLL) {
                IBinder r = mActiveReceiver;
                stopSession(true);
                FaceProtocol.sendError(r, FaceProtocol.FACE_ERROR_TIMEOUT, 0);
            }
        }, limitMs);

        Log.i(FaceProtocol.TAG, "Start ENROLL seq=" + seq + " pkg=" + pkg);
        mCamera.start(seq, surface, 85L);
    }

    private void handleExtCmd(int cmd, int param) {
        if (mSessionMode != MODE_ENROLL) return;
        if (cmd == FaceProtocol.CMD_ENROLL_RESUME) {
            mWaitingForResumeCmd = false;
            mEnrollPaused = false;
        } else if (cmd == FaceProtocol.CMD_ENROLL_RESET) {
            mEnrollSamples.clear();
            mWaitingForResumeCmd = false;
            mEnrollPaused = false;
        } else if (cmd == FaceProtocol.CMD_ENROLL_STOP) {
            mEnrollPaused = true;
        }
    }

    private void startAuth(int userId, IBinder receiver, String pkg, int timeoutMs) {
        if (mSessionMode == MODE_ENROLL) {
            FaceProtocol.sendError(receiver, FaceProtocol.FACE_ERROR_CANCELED, 0);
            return;
        }
        stopSession(false);
        if (mStore.count() == 0) {
            FaceProtocol.sendAuthFailed(receiver);
            return;
        }
        if (mFailedAuthAttempts >= 5) {
            FaceProtocol.sendError(receiver, FaceProtocol.FACE_ERROR_LOCKOUT, 0);
            return;
        }
        final int seq = ++mSessionSeq;
        mSessionMode = MODE_AUTH;
        mActiveReceiver = receiver;
        mActiveUserId = userId;
        mWarmupFrames = 1;
        mAuthConsecutiveMatches = 0;
        mAuthMatchedFaceId = 0;
        mAuthRejectedFrames = 0;
        mLastHintSentMs = 0L;
        mLastHintCode = 0;

        long limitMs = (timeoutMs >= 2000) ? timeoutMs : 5000L;
        mWorkerHandler.postDelayed(() -> {
            if (mSessionSeq == seq && mSessionMode == MODE_AUTH) {
                IBinder r = mActiveReceiver;
                stopSession(true);
                FaceProtocol.sendError(r, FaceProtocol.FACE_ERROR_TIMEOUT, 0);
            }
        }, limitMs);

        Log.i(FaceProtocol.TAG, "Start AUTH seq=" + seq + " pkg=" + pkg);
        mCamera.start(seq, null, 45L);
    }

    private void stopSession(boolean bumpSeq) {
        if (bumpSeq) mSessionSeq++;
        mSessionMode = MODE_IDLE;
        mActiveReceiver = null;
        mCamera.stop();
        if (mEnrollPreviewSurface != null) {
            try { mEnrollPreviewSurface.release(); } catch (Throwable ignored) {}
            mEnrollPreviewSurface = null;
        }
    }

    @Override
    public void onPreviewConfigured(int seq) {
        if (seq == mSessionSeq && mSessionMode == MODE_ENROLL) {
            FaceProtocol.sendAcquired(mActiveReceiver, FaceProtocol.ACQUIRED_CAMERA_OK, 0);
        }
    }

    @Override
    public void onCameraError(int seq) {
        if (seq != mSessionSeq || mSessionMode == MODE_IDLE) return;
        IBinder r = mActiveReceiver;
        int mode = mSessionMode;
        stopSession(true);
        if (mode == MODE_ENROLL) FaceProtocol.sendAcquired(r, FaceProtocol.ACQUIRED_CAMERA_FAIL, 0);
        FaceProtocol.sendError(r, FaceProtocol.FACE_ERROR_HW_UNAVAILABLE, 0);
    }

    @Override
    public void onLumaFrame(int seq, byte[] lumaY, int width, int height) {
        if (seq != mSessionSeq || mSessionMode == MODE_IDLE) return;
        if (mWarmupFrames > 0) {
            mWarmupFrames--;
            return;
        }
        if (mSessionMode == MODE_ENROLL) {
            if (mEnrollPaused) return;
            if (mWaitingForResumeCmd) {
                if (SystemClock.uptimeMillis() - mWaitingResumeSinceMs < 1100L) return;
                mWaitingForResumeCmd = false;
            }
        }

        FaceBiometricEngine.FrameResult fr = mEngine.analyze(lumaY, width, height, computeUprightCwDeg());
        if (!fr.ok) {
            emitThrottledHint(fr.hintCode);
            mAuthConsecutiveMatches = 0;
            return;
        }
        if (mSessionMode == MODE_ENROLL) handleEnrollFrame(fr);
        else if (mSessionMode == MODE_AUTH) handleAuthFrame(fr);
    }

    private void handleEnrollFrame(FaceBiometricEngine.FrameResult fr) {
        long now = SystemClock.uptimeMillis();
        if (now - mLastStepCaptureMs < 160L) return;
        if (mPrevThumb16 != null && FaceBiometricEngine.meanAbsDiff(mPrevThumb16, fr.previewThumb16) < 0.12f) {
            return;
        }
        if (!mEnrollSamples.isEmpty()) {
            float bestSim = -1f;
            for (float[] prev : mEnrollSamples) {
                float s = FaceBiometricEngine.cosineSimilarity(prev, fr.descriptor);
                if (s > bestSim) bestSim = s;
            }
            if (bestSim < ENROLL_MIN_BEST_SIM) {
                Log.w(FaceProtocol.TAG, String.format("Enroll person swap rejected (bestSim=%.3f)", bestSim));
                mEnrollSamples.clear();
                mPrevThumb16 = null;
                mWaitingForResumeCmd = true;
                mWaitingResumeSinceMs = now;
                FaceProtocol.sendAcquired(mActiveReceiver, FaceProtocol.ACQUIRED_NOT_SAME_PERSON, 0);
                return;
            }
        }

        mPrevThumb16 = fr.previewThumb16;
        mLastStepCaptureMs = now;
        mEnrollSamples.add(fr.descriptor);
        int step = mEnrollSamples.size();
        Log.i(FaceProtocol.TAG, "Enroll step " + step + "/" + mTargetEnrollSteps + " captured");

        if (step < mTargetEnrollSteps) {
            mWaitingForResumeCmd = true;
            mWaitingResumeSinceMs = now;
            FaceProtocol.sendAcquired(mActiveReceiver, FaceProtocol.ACQUIRED_STEP_NEXT, 0);
            return;
        }

        int newId = mStore.addEnrolledFace(mEnrollSamples);
        IBinder r = mActiveReceiver;
        int groupId = mActiveGroupId;
        mEnrollPaused = true;
        mFailedAuthAttempts = 0;
        Log.i(FaceProtocol.TAG, "Enrollment completed: faceId=" + newId);
        FaceProtocol.sendEnrollResult(r, newId, groupId, 0);
    }

    private void handleAuthFrame(FaceBiometricEngine.FrameResult fr) {
        int[] bestIdOut = new int[1];
        float score = mStore.matchBest(fr.descriptor, bestIdOut);
        int bestId = bestIdOut[0];
        Log.d(FaceProtocol.TAG, String.format("Auth score=%.3f faceId=%d conf=%.2f", score, bestId, fr.confidence));

        if (score >= AUTH_MATCH_THRESHOLD) {
            mAuthConsecutiveMatches = (mAuthMatchedFaceId == bestId) ? (mAuthConsecutiveMatches + 1) : 1;
            mAuthMatchedFaceId = bestId;
            if (mAuthConsecutiveMatches >= 2 || (score >= AUTH_FAST_MATCH_THRESHOLD && fr.confidence >= 0.42f)) {
                IBinder r = mActiveReceiver;
                int uid = mActiveUserId;
                Parcelable face = mStore.buildFaceParcelableForId(bestId);
                mFailedAuthAttempts = 0;
                Log.i(FaceProtocol.TAG, String.format("Auth SUCCEEDED: faceId=%d score=%.3f", bestId, score));
                stopSession(true);
                FaceProtocol.sendAuthSucceeded(r, face, uid);
            }
        } else {
            mAuthConsecutiveMatches = 0;
            if (++mAuthRejectedFrames >= 14) {
                mFailedAuthAttempts++;
                IBinder r = mActiveReceiver;
                Log.w(FaceProtocol.TAG, "Auth FAILED bestScore=" + score);
                stopSession(true);
                FaceProtocol.sendAcquired(r, FaceProtocol.ACQUIRED_COMPARE_FAIL, 0);
                FaceProtocol.sendAuthFailed(r);
            }
        }
    }

    private int computeUprightCwDeg() {
        int surfaceDeg = 0;
        if (mDisplayManager != null) {
            Display d = mDisplayManager.getDisplay(Display.DEFAULT_DISPLAY);
            if (d != null) {
                int rot = d.getRotation();
                if (rot == Surface.ROTATION_90) surfaceDeg = 90;
                else if (rot == Surface.ROTATION_180) surfaceDeg = 180;
                else if (rot == Surface.ROTATION_270) surfaceDeg = 270;
            }
        }
        return (mCamera.getSensorOrientation() + surfaceDeg) % 360;
    }

    private void emitThrottledHint(int code) {
        long now = SystemClock.uptimeMillis();
        if (now - mLastHintSentMs >= ((code == mLastHintCode) ? 550L : 260L)) {
            mLastHintSentMs = now;
            mLastHintCode = code;
            FaceProtocol.sendAcquired(mActiveReceiver, code, 0);
        }
    }
}
