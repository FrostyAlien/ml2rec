#ifndef ML_EYE_TRACKER_H_
#define ML_EYE_TRACKER_H_ 1

/*
** Copyright 2017-2024, The Khronos Group Inc.
**
** SPDX-License-Identifier: Apache-2.0 OR MIT
*/

/*
** This header is generated from the Khronos OpenXR XML API Registry.
**
*/


#ifdef __cplusplus
extern "C" {
#endif


#ifndef XR_ML_eye_tracker

// XR_ML_eye_tracker is a preprocessor guard. Do not pass it to API calls.
#define XR_ML_eye_tracker 1
XR_DEFINE_HANDLE(XrEyeTrackerML)
#define XR_ML_eye_tracker_SPEC_VERSION    1
#define XR_ML_EYE_TRACKER_EXTENSION_NAME  "XR_ML_eye_tracker"
#define XR_ERROR_EYE_TRACKER_PERMISSION_DENIED_ML ((XrResult) -1000484000U)
#define XR_ERROR_PUPIL_SIZE_PERMISSION_DENIED_ML ((XrResult) -1000484001U)
#define XR_OBJECT_TYPE_EYE_TRACKER_ML     ((XrObjectType) 1000484000U)
#define XR_TYPE_EYE_TRACKER_CREATE_INFO_ML ((XrStructureType) 1000484001U)
#define XR_TYPE_EYE_TRACKER_STATIC_DATA_GET_INFO_ML ((XrStructureType) 1000484002U)
#define XR_TYPE_EYE_TRACKER_STATIC_DATA_ML ((XrStructureType) 1000484003U)
#define XR_TYPE_EYE_TRACKER_GAZE_BEHAVIOR_GET_INFO_ML ((XrStructureType) 1000484004U)
#define XR_TYPE_EYE_TRACKER_GAZE_BEHAVIOR_ML ((XrStructureType) 1000484005U)
#define XR_TYPE_EYE_TRACKER_GAZE_BEHAVIOR_META_DATA_ML ((XrStructureType) 1000484006U)
#define XR_TYPE_EYE_TRACKER_GEOMETRIC_DATA_GET_INFO_ML ((XrStructureType) 1000484007U)
#define XR_TYPE_EYE_TRACKER_GEOMETRIC_DATA_ML ((XrStructureType) 1000484008U)
#define XR_TYPE_EYE_TRACKER_PUPIL_DATA_GET_INFO_ML ((XrStructureType) 1000484009U)
#define XR_TYPE_EYE_TRACKER_PUPIL_DATA_ML ((XrStructureType) 1000484010U)
#define XR_TYPE_SYSTEM_EYE_TRACKER_PROPERTIES_ML ((XrStructureType) 1000484011U)
#define XR_TYPE_EYE_TRACKER_POSES_GET_INFO_ML ((XrStructureType) 1000484012U)
#define XR_TYPE_EYE_TRACKER_POSES_ML      ((XrStructureType) 1000484013U)
#define XR_TYPE_EYE_TRACKER_POSE_ML       ((XrStructureType) 1000484014U)

typedef enum XrEyeML {
    XR_EYE_LEFT_ML = 1,
    XR_EYE_RIGHT_ML = 2,
    XR_EYE_MAX_ENUM_ML = 0x7FFFFFFF
} XrEyeML;

typedef enum XrEyeTrackerPoseTypeML {
    XR_EYE_TRACKER_POSE_TYPE_GAZE_ML = 0,
    XR_EYE_TRACKER_POSE_TYPE_LEFT_ML = 1,
    XR_EYE_TRACKER_POSE_TYPE_RIGHT_ML = 2,
    XR_EYE_TRACKER_POSE_TYPE_FIXATION_ML = 3,
    XR_EYE_TRACKER_POSE_TYPE_COUNT_ML = 4,
    XR_EYE_TRACKER_POSE_TYPE_MAX_ENUM_ML = 0x7FFFFFFF
} XrEyeTrackerPoseTypeML;

typedef enum XrEyeTrackerConfidenceML {
    XR_EYE_TRACKER_CONFIDENCE_LOW_ML = 0,
    XR_EYE_TRACKER_CONFIDENCE_MEDIUM_ML = 1,
    XR_EYE_TRACKER_CONFIDENCE_HIGH_ML = 2,
    XR_EYE_TRACKER_CONFIDENCE_MAX_ENUM_ML = 0x7FFFFFFF
} XrEyeTrackerConfidenceML;

typedef enum XrEyeTrackerGazeBehaviorTypeML {
    XR_EYE_TRACKER_GAZE_BEHAVIOR_TYPE_UNKNOWN_ML = 0,
    XR_EYE_TRACKER_GAZE_BEHAVIOR_TYPE_EYES_CLOSED_ML = 1,
    XR_EYE_TRACKER_GAZE_BEHAVIOR_TYPE_BLINK_ML = 2,
    XR_EYE_TRACKER_GAZE_BEHAVIOR_TYPE_BLINK_LEFT_ML = 3,
    XR_EYE_TRACKER_GAZE_BEHAVIOR_TYPE_BLINK_RIGHT_ML = 4,
    XR_EYE_TRACKER_GAZE_BEHAVIOR_TYPE_FIXATION_ML = 5,
    XR_EYE_TRACKER_GAZE_BEHAVIOR_TYPE_PURSUIT_ML = 6,
    XR_EYE_TRACKER_GAZE_BEHAVIOR_TYPE_SACCADE_ML = 7,
    XR_EYE_TRACKER_GAZE_BEHAVIOR_TYPE_MAX_ENUM_ML = 0x7FFFFFFF
} XrEyeTrackerGazeBehaviorTypeML;
typedef XrFlags64 XrEyeTrackerPoseFlagsML;

// Flag bits for XrEyeTrackerPoseFlagsML
static const XrEyeTrackerPoseFlagsML XR_EYE_TRACKER_POSE_GAZE_BIT_ML = 0x00000001;
static const XrEyeTrackerPoseFlagsML XR_EYE_TRACKER_POSE_LEFT_BIT_ML = 0x00000002;
static const XrEyeTrackerPoseFlagsML XR_EYE_TRACKER_POSE_RIGHT_BIT_ML = 0x00000004;
static const XrEyeTrackerPoseFlagsML XR_EYE_TRACKER_POSE_FIXATION_BIT_ML = 0x00000008;

typedef struct XrSystemEyeTrackerPropertiesML {
    XrStructureType       type;
    void* XR_MAY_ALIAS    next;
    XrBool32              supportsEyeTracking;
} XrSystemEyeTrackerPropertiesML;

typedef struct XrEyeTrackerCreateInfoML {
    XrStructureType             type;
    const void* XR_MAY_ALIAS    next;
} XrEyeTrackerCreateInfoML;

typedef struct XrEyeTrackerStaticDataGetInfoML {
    XrStructureType             type;
    const void* XR_MAY_ALIAS    next;
} XrEyeTrackerStaticDataGetInfoML;

typedef struct XrEyeTrackerStaticDataML {
    XrStructureType       type;
    void* XR_MAY_ALIAS    next;
    float                 eyeWidthMax;
    float                 eyeHeightMax;
} XrEyeTrackerStaticDataML;

typedef struct XrEyeTrackerGeometricDataGetInfoML {
    XrStructureType             type;
    const void* XR_MAY_ALIAS    next;
} XrEyeTrackerGeometricDataGetInfoML;

typedef struct XrEyeTrackerGeometricDataML {
    XrStructureType       type;
    void* XR_MAY_ALIAS    next;
    XrEyeML               eye;
    XrTime                time;
    XrBool32              valid;
    float                 eyeOpenness;
    XrVector2f            eyeInSkullPosition;
} XrEyeTrackerGeometricDataML;

typedef struct XrEyeTrackerPupilDataGetInfoML {
    XrStructureType             type;
    const void* XR_MAY_ALIAS    next;
} XrEyeTrackerPupilDataGetInfoML;

typedef struct XrEyeTrackerPupilDataML {
    XrStructureType       type;
    void* XR_MAY_ALIAS    next;
    XrEyeML               eye;
    XrTime                time;
    XrBool32              valid;
    float                 pupilDiameter;
} XrEyeTrackerPupilDataML;

typedef struct XrEyeTrackerGazeBehaviorGetInfoML {
    XrStructureType             type;
    const void* XR_MAY_ALIAS    next;
} XrEyeTrackerGazeBehaviorGetInfoML;

typedef struct XrEyeTrackerGazeBehaviorML {
    XrStructureType                   type;
    void* XR_MAY_ALIAS                next;
    XrTime                            time;
    XrBool32                          valid;
    XrEyeTrackerGazeBehaviorTypeML    gazeBehaviourType;
    XrTime                            onsetTime;
    XrDuration                        duration;
} XrEyeTrackerGazeBehaviorML;

// XrEyeTrackerGazeBehaviorMetaDataML extends XrEyeTrackerGazeBehaviorML
typedef struct XrEyeTrackerGazeBehaviorMetaDataML {
    XrStructureType       type;
    void* XR_MAY_ALIAS    next;
    XrBool32              valid;
    float                 amplitude;
    float                 angle;
    float                 velocity;
} XrEyeTrackerGazeBehaviorMetaDataML;

typedef struct XrEyeTrackerPosesGetInfoML {
    XrStructureType             type;
    const void* XR_MAY_ALIAS    next;
    XrSpace                     baseSpace;
    XrTime                      time;
    XrEyeTrackerPoseFlagsML     poseFlags;
} XrEyeTrackerPosesGetInfoML;

typedef struct XrEyeTrackerPoseML {
    XrStructureType             type;
    void* XR_MAY_ALIAS          next;
    XrBool32                    valid;
    XrPosef                     pose;
    XrTime                      time;
    XrEyeTrackerConfidenceML    confidence;
} XrEyeTrackerPoseML;

typedef struct XrEyeTrackerPosesML {
    XrStructureType       type;
    void* XR_MAY_ALIAS    next;
    XrEyeTrackerPoseML    pose[XR_EYE_TRACKER_POSE_TYPE_COUNT_ML];
} XrEyeTrackerPosesML;

typedef XrResult (XRAPI_PTR *PFN_xrCreateEyeTrackerML)(XrSession session, const XrEyeTrackerCreateInfoML* createInfo, XrEyeTrackerML* eyeTracker);
typedef XrResult (XRAPI_PTR *PFN_xrDestroyEyeTrackerML)(XrEyeTrackerML eyeTracker);
typedef XrResult (XRAPI_PTR *PFN_xrGetEyeTrackerStaticDataML)(XrEyeTrackerML eyeTracker, const XrEyeTrackerStaticDataGetInfoML* info, XrEyeTrackerStaticDataML* staticData);
typedef XrResult (XRAPI_PTR *PFN_xrGetEyeTrackerGeometricDataML)(XrEyeTrackerML eyeTracker, const XrEyeTrackerGeometricDataGetInfoML* info, uint32_t geometricDataCapacityInput, uint32_t* geometricDataCountOutput, XrEyeTrackerGeometricDataML* geometricDatas);
typedef XrResult (XRAPI_PTR *PFN_xrGetEyeTrackerPupilDataML)(XrEyeTrackerML eyeTracker, const XrEyeTrackerPupilDataGetInfoML* info, uint32_t pupilDataCapacityInput, uint32_t* pupilDataCountOutput, XrEyeTrackerPupilDataML* pupilDatas);
typedef XrResult (XRAPI_PTR *PFN_xrGetEyeTrackerGazeBehaviorML)(XrEyeTrackerML eyeTracker, const XrEyeTrackerGazeBehaviorGetInfoML* info, XrEyeTrackerGazeBehaviorML* gazeData);
typedef XrResult (XRAPI_PTR *PFN_xrGetEyeTrackerPosesML)(XrEyeTrackerML eyeTracker, const XrEyeTrackerPosesGetInfoML* info, XrEyeTrackerPosesML* eyePoses);

#ifndef XR_NO_PROTOTYPES
#ifdef XR_EXTENSION_PROTOTYPES
XRAPI_ATTR XrResult XRAPI_CALL xrCreateEyeTrackerML(
    XrSession                                   session,
    const XrEyeTrackerCreateInfoML*             createInfo,
    XrEyeTrackerML*                             eyeTracker);

XRAPI_ATTR XrResult XRAPI_CALL xrDestroyEyeTrackerML(
    XrEyeTrackerML                              eyeTracker);

XRAPI_ATTR XrResult XRAPI_CALL xrGetEyeTrackerStaticDataML(
    XrEyeTrackerML                              eyeTracker,
    const XrEyeTrackerStaticDataGetInfoML*      info,
    XrEyeTrackerStaticDataML*                   staticData);

XRAPI_ATTR XrResult XRAPI_CALL xrGetEyeTrackerGeometricDataML(
    XrEyeTrackerML                              eyeTracker,
    const XrEyeTrackerGeometricDataGetInfoML*   info,
    uint32_t                                    geometricDataCapacityInput,
    uint32_t*                                   geometricDataCountOutput,
    XrEyeTrackerGeometricDataML*                geometricDatas);

XRAPI_ATTR XrResult XRAPI_CALL xrGetEyeTrackerPupilDataML(
    XrEyeTrackerML                              eyeTracker,
    const XrEyeTrackerPupilDataGetInfoML*       info,
    uint32_t                                    pupilDataCapacityInput,
    uint32_t*                                   pupilDataCountOutput,
    XrEyeTrackerPupilDataML*                    pupilDatas);

XRAPI_ATTR XrResult XRAPI_CALL xrGetEyeTrackerGazeBehaviorML(
    XrEyeTrackerML                              eyeTracker,
    const XrEyeTrackerGazeBehaviorGetInfoML*    info,
    XrEyeTrackerGazeBehaviorML*                 gazeData);

XRAPI_ATTR XrResult XRAPI_CALL xrGetEyeTrackerPosesML(
    XrEyeTrackerML                              eyeTracker,
    const XrEyeTrackerPosesGetInfoML*           info,
    XrEyeTrackerPosesML*                        eyePoses);
#endif /* XR_EXTENSION_PROTOTYPES */
#endif /* !XR_NO_PROTOTYPES */
#endif /* XR_ML_eye_tracker */

#ifdef __cplusplus
}
#endif

#endif
