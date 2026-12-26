// xHE-AAC (FDK) dynamic loader declarations for butt
//
// Loads libfdk-xhe-aac-0.dll at runtime so butt runs with and without the DLL.

#ifndef XHE_DLL_H
#define XHE_DLL_H

#include <fdk-xhe-aac/xHEAACEnc.h>

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheConfigOpenPtr)(IIS_XHEAACENC_CONFIG_INSTANCE_HANDLE *, int const, IIS_XHEAACENC_CHANNELCONFIG const);
extern xheConfigOpenPtr xheConfigOpen_butt;

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheConfigAddIntPtr)(IIS_XHEAACENC_CONFIG_INSTANCE_HANDLE, IIS_XHEAACENC_PARAMETER const, int const);
extern xheConfigAddIntPtr xheConfigAddInt_butt;

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheConfigAddFloatPtr)(IIS_XHEAACENC_CONFIG_INSTANCE_HANDLE, IIS_XHEAACENC_PARAMETER const, float const);
extern xheConfigAddFloatPtr xheConfigAddFloat_butt;

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheConfigFinalizePtr)(IIS_XHEAACENC_CONFIG_INSTANCE_HANDLE const);
extern xheConfigFinalizePtr xheConfigFinalize_butt;

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheConfigDeletePtr)(IIS_XHEAACENC_CONFIG_INSTANCE_HANDLE);
extern xheConfigDeletePtr xheConfigDelete_butt;

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheOpenPtr)(IIS_XHEAACENC_INSTANCE_HANDLE *, IIS_XHEAACENC_CONFIG_INSTANCE_HANDLE const);
extern xheOpenPtr xheOpen_butt;

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheDeletePtr)(IIS_XHEAACENC_INSTANCE_HANDLE);
extern xheDeletePtr xheDelete_butt;

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheEncodeFramePtr)(IIS_XHEAACENC_INSTANCE_HANDLE, float const *const, int const, unsigned char *const, int *const, unsigned int const, IIS_XHEAACENC_AUINFO *const);
extern xheEncodeFramePtr xheEncodeFrame_butt;

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheGetParamPtr)(IIS_XHEAACENC_INSTANCE_HANDLE, IIS_XHEAACENC_PARAMETER const, IIS_XHEAACENC_PARAM_FORMAT const, void *const, int const);
extern xheGetParamPtr xheGetParam_butt;

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheGetEncoderStatePtr)(IIS_XHEAACENC_INSTANCE_HANDLE, IIS_XHEAACENC_ENCODER_STATE *const);
extern xheGetEncoderStatePtr xheGetEncoderState_butt;

typedef IIS_XHEAACENC_RETURN_CODE(IIS_XHEAACAPI *xheGetAscInfoPtr)(IIS_XHEAACENC_INSTANCE_HANDLE const, IIS_XHEAACENC_ASCINFO *const);
extern xheGetAscInfoPtr xheGetAscInfo_butt;

extern int g_xhe_lib_available;

#endif // XHE_DLL_H
