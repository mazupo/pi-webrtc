#include "tracker/nv_mot_tracker.h"

#include <EGL/egl.h>
#include <nvbufsurface.h>

#include "nvdstracker.h"

#include "common/logging.h"
#include "common/shared_library.h"

namespace {

struct NvMotLibrary {
    decltype(NvMOT_Init) *Init = nullptr;
    decltype(NvMOT_Query) *Query = nullptr;
    decltype(NvMOT_Process) *Process = nullptr;
    decltype(NvMOT_DeInit) *DeInit = nullptr;
    bool loaded = false;

    // Must match the version of the headers.
    NvMotLibrary() {
        void *library = OpenSharedLibrary(NVMOT_LIBRARY);
        if (!library) {
            ERROR_PRINT("Object tracking needs DeepStream: %s", dlerror());
            return;
        }
        loaded = LoadFunction(library, "NvMOT_Init", Init) &&
                 LoadFunction(library, "NvMOT_Query", Query) &&
                 LoadFunction(library, "NvMOT_Process", Process) &&
                 LoadFunction(library, "NvMOT_DeInit", DeInit);
        if (!loaded) {
            ERROR_PRINT("Object tracking cannot use %s", NVMOT_LIBRARY);
        }
    }
};

const NvMotLibrary &NvMot() {
    static const NvMotLibrary library;
    return library;
}

} // namespace

std::unique_ptr<NvMotTracker> NvMotTracker::Create(const std::string &config_path, int width,
                                                   int height) {
    std::unique_ptr<NvMotTracker> tracker(new NvMotTracker());
    if (!NvMot().loaded || !tracker->Init(config_path, width, height)) {
        return nullptr;
    }
    INFO_PRINT("Object tracking uses %s for %dx%d", config_path.c_str(), width, height);
    return tracker;
}

NvMotTracker::~NvMotTracker() {
    if (context_) {
        NvMot().DeInit(context_);
    }
}

bool NvMotTracker::Init(const std::string &config_path, int width, int height) {
    // NvMOT needs EGL.
    EGLDisplay egl_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (egl_display != EGL_NO_DISPLAY) {
        EGLint major = 0, minor = 0;
        if (eglInitialize(egl_display, &major, &minor)) {
            INFO_PRINT("NvMOT: EGL initialized (version %d.%d)", major, minor);
        } else {
            ERROR_PRINT("NvMOT: eglInitialize failed (error=0x%x)", eglGetError());
        }
    } else {
        ERROR_PRINT("NvMOT: eglGetDisplay failed, visual tracker may not work");
    }

    char *path = const_cast<char *>(config_path.c_str());
    const auto path_length = static_cast<uint16_t>(config_path.size());

    // Must be multiples of 32.
    const uint32_t aligned_w = (static_cast<uint32_t>(width) + 31) & ~31u;
    const uint32_t aligned_h = (static_cast<uint32_t>(height) + 31) & ~31u;

    NvMOTPerTransformBatchConfig tbc{};
    tbc.bufferType = NVBUF_MEM_SURFACE_ARRAY;
    tbc.maxWidth = aligned_w;
    tbc.maxHeight = aligned_h;
    tbc.maxPitch = aligned_w * 4; // RGBA
    tbc.maxSize = tbc.maxPitch * aligned_h;

    NvMOTConfig mot_config{};
    mot_config.computeConfig = NVMOTCOMP_ANY;
    mot_config.maxStreams = 1;
    mot_config.maxBufSurfAddrSize = 1;
    mot_config.numTransforms = 1;
    mot_config.perTransformBatchConfig = &tbc;
    mot_config.customConfigFilePathSize = path_length;
    mot_config.customConfigFilePath = path;

    NvMOTConfigResponse response{};
    NvMOTContextHandle handle = nullptr;
    NvMOTStatus status = NvMot().Init(&mot_config, &handle, &response);
    if (status != NvMOTStatus_OK || !handle) {
        ERROR_PRINT("Objects are not tracked. The tracker does not start with %s (status %d).",
                    config_path.c_str(), static_cast<int>(status));
        return false;
    }
    context_ = handle;

    NvMOTQuery query{};
    query.contextHandle = context_;
    auto format = NVBUF_COLOR_FORMAT_RGBA;
    if (NvMot().Query(path_length, path, &query) == NvMOTStatus_OK) {
        format = query.colorFormats[0];
        if (query.maxTargetsPerStream > 0) {
            max_targets_ = query.maxTargetsPerStream;
        }
    }

    picture_ = NvDmaBuffer::CreatePitch(aligned_w, aligned_h, format);
    return picture_ != nullptr;
}

void NvMotTracker::SetPicture(const FrameBufferRef &frame) {
    has_picture_ = picture_->ConvertFrom(frame->GetDmaFd());
}

void NvMotTracker::Track(DetectionResults &results) {
    std::vector<NvMOTObjToTrack> found(results.boxes.size());
    for (size_t i = 0; i < found.size(); ++i) {
        const auto &box = results.boxes[i];
        found[i].classId = static_cast<uint16_t>(box.class_id);
        found[i].bbox = {box.x, box.y, box.w, box.h};
        found[i].confidence = box.confidence;
        found[i].doTracking = true;
        labels_[box.class_id] = box.label;
    }

    const bool mapped = has_picture_ && NvBufSurfaceMapEglImage(picture_->surface(), 0) == 0;
    NvBufSurfaceParams *picture = &picture_->surface()->surfaceList[0];

    NvMOTFrame frame{};
    frame.frameNum = frame_num_++;
    frame.srcFrameWidth = results.src_width;
    frame.srcFrameHeight = results.src_height;
    frame.timeStamp = static_cast<time_t>(results.timestamp_us / 1000000);
    frame.timeStampValid = true;
    frame.doTracking = true;
    frame.numBuffers = mapped ? 1 : 0;
    frame.bufferList = mapped ? &picture : nullptr;
    frame.objectsIn.detectionDone = true;
    frame.objectsIn.list = found.data();
    frame.objectsIn.numAllocated = found.size();
    frame.objectsIn.numFilled = found.size();

    NvMOTProcessParams params{};
    params.numFrames = 1;
    params.frameList = &frame;

    std::vector<NvMOTTrackedObj> tracked(max_targets_);
    NvMOTTrackedObjList tracked_list{};
    tracked_list.frameNum = frame.frameNum;
    tracked_list.valid = true;
    tracked_list.list = tracked.data();
    tracked_list.numAllocated = tracked.size();
    NvMOTTrackedObjBatch batch{};
    batch.list = &tracked_list;
    batch.numAllocated = 1;
    batch.numFilled = 1;

    const NvMOTStatus status = NvMot().Process(context_, &params, &batch);
    if (mapped) {
        NvBufSurfaceUnMapEglImage(picture_->surface(), 0);
    }
    if (status != NvMOTStatus_OK) {
        if (const int count = failures_.Add()) {
            ERROR_PRINT("The tracker failed on %d frames (status %d)", count,
                        static_cast<int>(status));
        }
        return;
    }
    results.boxes.clear();
    for (uint32_t i = 0; i < tracked_list.numFilled; ++i) {
        const auto &object = tracked_list.list[i];
        results.boxes.push_back({object.bbox.x, object.bbox.y, object.bbox.width,
                                 object.bbox.height, object.classId, object.confidence,
                                 labels_[object.classId], static_cast<int>(object.trackingId)});
    }
}
