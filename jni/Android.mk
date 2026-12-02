LOCAL_PATH := $(call my-dir)

include $(CLEAR_VARS)
LOCAL_MODULE := gangdefense

# Garanta que mod/amlmod.h, mod/logger.h e mod/config.h estejam em jni/include/mod/
LOCAL_C_INCLUDES := $(LOCAL_PATH) $(LOCAL_PATH)/include

LOCAL_SRC_FILES := main.cpp

LOCAL_LDLIBS := -llog -landroid
LOCAL_CFLAGS := -O2

include $(BUILD_SHARED_LIBRARY)
