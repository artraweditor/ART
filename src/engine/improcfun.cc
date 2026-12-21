/* -*- C++ -*-
 *  This file is part of ART.
 *
 *  Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
 *  Copyright (c) 2017-2026 Alberto Griggio <alberto.griggio@gmail.com>
 *
 *  ART is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation, either version 3 of the License, or
 *  (at your option) any later version.
 *
 *  ART is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with ART.  If not, see <http://www.gnu.org/licenses/>.
 */
#include <cmath>
#include <glib.h>
#include <glibmm.h>
#ifdef _OPENMP
#include <omp.h>
#endif

#include "../utils/ppversion.h"
#include "StopWatch.h"
#include "alignedbuffer.h"
#include "calc_distort.h"
#include "clutstore.h"
#include "color.h"
#include "curves.h"
#include "gpu/gpu.h"
#include "iccmatrices.h"
#include "pipelineprofile.h"
#include "iccstore.h"
#include "imagesource.h"
#include "improccoordinator.h"
#include "improcfun.h"
#include "mytime.h"
#include "refreshmap.h"
#include "rt_math.h"
#include "rtengine.h"
#include "rtthumbnail.h"
#include "utils.h"

#ifdef ART_USE_VULKAN
#include "gpu/vk_context.h"
#endif

namespace art { namespace engine {

using namespace procparams;

extern const Settings *settings;

ImProcFunctions::ImProcFunctions(const ProcParams *iparams, bool imultiThread):
    monitor(nullptr),
    monitorTransform(nullptr),
    params(iparams),
    scale(1),
    multiThread(imultiThread),
    cur_pipeline(Pipeline::OUTPUT),
    dcpProf(nullptr),
    dcpApplyState(nullptr),
    pipetteBuffer(nullptr),
    lumimul{},
    offset_x(0),
    offset_y(0),
    full_width(-1),
    full_height(-1),
    histToneCurve(nullptr),
    histCCurve(nullptr),
    histLCurve(nullptr),
    show_sharpening_mask(false),
    plistener(nullptr),
    progress_step(0),
    progress_end(1),
    gpuPool_(nullptr)
{
}

ImProcFunctions::~ImProcFunctions()
{
    if (monitorTransform) {
        cmsDeleteTransform(monitorTransform);
    }
#ifdef ART_USE_VULKAN
    if (gpuPool_) {
        delete gpuPool_;
    }
#endif
}

void ImProcFunctions::setScale(double iscale) { scale = iscale; }

gpu::BufferPool *ImProcFunctions::getGPUPool()
{
#ifdef ART_USE_VULKAN
    auto ctx = getGPUContext();
    if (ctx) {
        if (!gpuPool_) {
            gpuPool_ = new gpu::BufferPool(*ctx);
        }
        return gpuPool_;
    }
#endif
    return nullptr;
}


gpu::Context *ImProcFunctions::getGPUContext()
{
#ifdef ART_USE_VULKAN
    if (cur_pipeline == Pipeline::OUTPUT || cur_pipeline == Pipeline::PREVIEW) {
        return gpu::Context::get();
    }
#endif
    return nullptr;
}

void ImProcFunctions::updateColorProfiles(const Glib::ustring &monitorProfile,
                                          RenderingIntent monitorIntent,
                                          bool softProof, GamutCheck gamutCheck)
{
    // set up monitor transform
    if (monitorTransform) {
        cmsDeleteTransform(monitorTransform);
    }
    gamutWarning.reset(nullptr);
    monitorFast.reset();

    monitorTransform = nullptr;
    monitor = nullptr;

    if (settings->color_mgmt_mode !=
        Settings::ColorManagementMode::APPLICATION) {
        monitor = ICCStore::getInstance()->getActiveMonitorProfile();
    } else {
        if (!monitorProfile.empty()) {
            monitor = ICCStore::getInstance()->getProfile(monitorProfile);
        }
    }

    if (monitor) {
        art::utils::MyMutex::MyLock lcmsLock(*lcmsMutex);

        cmsUInt32Number flags;
        // cmsHPROFILE iprof  = cmsCreateLab4Profile (nullptr);
        cmsHPROFILE iprof = nullptr;
        if (params->icm.outputProfile ==
            procparams::ColorManagementParams::NoProfileString) {
            iprof = ICCStore::getInstance()->workingSpace(
                params->icm.workingProfile);
        } else {
            iprof =
                ICCStore::getInstance()->getProfile(params->icm.outputProfile);
        }
        if (!iprof) {
            iprof = ICCStore::getInstance()->getsRGBProfile();
        }

        cmsHPROFILE gamutprof = nullptr;
        cmsUInt32Number gamutbpc = 0;
        RenderingIntent gamutintent = RI_RELATIVE;

        bool softProofCreated = false;
        cmsHPROFILE oprof = nullptr;
        RenderingIntent outIntent;

        if (softProof) {
            flags =
                cmsFLAGS_SOFTPROOFING | cmsFLAGS_NOOPTIMIZE | cmsFLAGS_NOCACHE;

            if (!settings->printerProfile.empty()) {
                oprof = ICCStore::getInstance()->getProfile(
                    settings->printerProfile);
                if (settings->printerBPC) {
                    flags |= cmsFLAGS_BLACKPOINTCOMPENSATION;
                }
                outIntent = settings->printerIntent;
                // } else {
                //     oprof =
                //     ICCStore::getInstance()->getProfile(params->icm.outputProfile);
                //     if (params->icm.outputBPC) {
                //         flags |= cmsFLAGS_BLACKPOINTCOMPENSATION;
                //     }
                //     outIntent = params->icm.outputIntent;
            }

            if (oprof) {
                // NOCACHE is for thread safety, NOOPTIMIZE for precision

                // if (gamutCheck) {
                //     flags |= cmsFLAGS_GAMUTCHECK;
                // }

                const auto make_gamma_table = [](cmsHPROFILE prof,
                                                 cmsTagSignature tag) -> void {
                    cmsToneCurve *tc =
                        static_cast<cmsToneCurve *>(cmsReadTag(prof, tag));
                    if (tc) {
                        const cmsUInt16Number *table =
                            cmsGetToneCurveEstimatedTable(tc);
                        cmsToneCurve *tc16 = cmsBuildTabulatedToneCurve16(
                            nullptr, cmsGetToneCurveEstimatedTableEntries(tc),
                            table);
                        if (tc16) {
                            cmsWriteTag(prof, tag, tc16);
                            cmsFreeToneCurve(tc16);
                        }
                    }
                };

                cmsHPROFILE softproof = ProfileContent(oprof).toProfile();
                if (softproof) {
                    make_gamma_table(softproof, cmsSigRedTRCTag);
                    make_gamma_table(softproof, cmsSigGreenTRCTag);
                    make_gamma_table(softproof, cmsSigBlueTRCTag);
                }

                monitorTransform = cmsCreateProofingTransform(
                    iprof, TYPE_RGB_FLT, // TYPE_Lab_FLT,
                    monitor, TYPE_RGB_FLT, softproof, monitorIntent, outIntent,
                    flags);

                if (softproof) {
                    cmsCloseProfile(softproof);
                }

                if (monitorTransform) {
                    softProofCreated = true;
                }

                // if (gamutCheck == GAMUT_CHECK_OUTPUT) {
                //     gamutprof = oprof;
                //     if (params->icm.outputBPC) {
                //         gamutbpc = cmsFLAGS_BLACKPOINTCOMPENSATION;
                //     }
                //     gamutintent = outIntent;
                // }
            }
        }

        if (gamutCheck == GAMUT_CHECK_MONITOR) {
            gamutprof = monitor;
            if (settings->monitorBPC) {
                gamutbpc = cmsFLAGS_BLACKPOINTCOMPENSATION;
            }
            gamutintent = monitorIntent;
        } else if (gamutCheck == GAMUT_CHECK_OUTPUT) {
            if (!oprof) {
                oprof = ICCStore::getInstance()->getProfile(
                    params->icm.outputProfile);
                if (params->icm.outputBPC) {
                    flags |= cmsFLAGS_BLACKPOINTCOMPENSATION;
                }
                outIntent = params->icm.outputIntent;
            }
            gamutprof = oprof;
            if (params->icm.outputBPC) {
                gamutbpc = cmsFLAGS_BLACKPOINTCOMPENSATION;
            }
            gamutintent = outIntent;
        }

        if (!softProofCreated) {
            flags = cmsFLAGS_NOOPTIMIZE | cmsFLAGS_NOCACHE;

            if (settings->monitorBPC) {
                flags |= cmsFLAGS_BLACKPOINTCOMPENSATION;
            }

            monitorTransform =
                cmsCreateTransform(iprof, TYPE_RGB_FLT, monitor, TYPE_RGB_FLT,
                                   monitorIntent, flags);
        }

        if (!softProofCreated && monitorTransform && !gamutCheck &&
            monitorIntent == RI_RELATIVE) {
            monitorFast = MonitorMatrixTransform::create(iprof, monitor);
        }

        if (gamutCheck && gamutprof) {
            gamutWarning.reset(
                new GamutWarning(gamutprof, gamutintent, gamutbpc));
        }

        //        cmsCloseProfile (iprof);
    }
}

void ImProcFunctions::firstAnalysis(const Imagefloat *const original,
                                    const ProcParams &params, LUTu &histogram)
{
    original->syncCpu();

    TMatrix wprof =
        ICCStore::getInstance()->workingSpaceMatrix(params.icm.workingProfile);

    lumimul[0] = wprof[1][0];
    lumimul[1] = wprof[1][1];
    lumimul[2] = wprof[1][2];
    int W = original->getWidth();
    int H = original->getHeight();

    float lumimulf[3] = {static_cast<float>(lumimul[0]),
                         static_cast<float>(lumimul[1]),
                         static_cast<float>(lumimul[2])};

    // calculate histogram of the y channel needed for contrast curve
    // calculation in exposure adjustments
    histogram.clear();

    if (multiThread) {

#ifdef _OPENMP
        const int numThreads =
            min(max(W * H / (int)histogram.getSize(), 1), omp_get_num_procs());
#pragma omp parallel num_threads(numThreads) if (numThreads > 1)
#endif
        {
            LUTu hist(histogram.getSize());
            hist.clear();
#ifdef _OPENMP
#pragma omp for nowait
#endif

            for (int i = 0; i < H; i++) {
                for (int j = 0; j < W; j++) {

                    float r = original->r(i, j);
                    float g = original->g(i, j);
                    float b = original->b(i, j);

                    int y =
                        (lumimulf[0] * r + lumimulf[1] * g + lumimulf[2] * b);
                    hist[y]++;
                }
            }

#ifdef _OPENMP
#pragma omp critical
#endif
            histogram += hist;
        }
#ifdef _OPENMP
        static_cast<void>(numThreads); // to silence cppcheck warning
#endif
    } else {
        for (int i = 0; i < H; i++) {
            for (int j = 0; j < W; j++) {

                float r = original->r(i, j);
                float g = original->g(i, j);
                float b = original->b(i, j);

                int y = (lumimulf[0] * r + lumimulf[1] * g + lumimulf[2] * b);
                histogram[y]++;
            }
        }
    }
}

namespace {

void proPhotoBlue(Imagefloat *rgb, bool multiThread)
{
    // TODO
    const int W = rgb->getWidth();
    const int H = rgb->getHeight();
#ifdef _OPENMP
#pragma omp parallel for if (multiThread)
#endif
    for (int y = 0; y < H; ++y) {
        int x = 0;
#ifdef ART_SIMD
        for (; x < W - 3; x += 4) {
            vfloat rv = LVF(rgb->r(y, x));
            vfloat gv = LVF(rgb->g(y, x));
            vmask zeromask = vorm(vmaskf_eq(rv, ZEROV), vmaskf_eq(gv, ZEROV));
            if (_mm_movemask_ps((vfloat)zeromask)) {
                for (int k = 0; k < 4; ++k) {
                    float r = rgb->r(y, x + k);
                    float g = rgb->g(y, x + k);
                    float b = rgb->b(y, x + k);

                    if ((r == 0.0f || g == 0.0f) &&
                        art::engine::min(r, g, b) >= 0.f) {
                        float h, s, v;
                        Color::rgb2hsv(r, g, b, h, s, v);
                        s *= 0.99f;
                        Color::hsv2rgb(h, s, v, rgb->r(y, x + k),
                                       rgb->g(y, x + k), rgb->b(y, x + k));
                    }
                }
            }
        }
#endif
        for (; x < W; ++x) {
            float r = rgb->r(y, x);
            float g = rgb->g(y, x);
            float b = rgb->b(y, x);

            if ((r == 0.0f || g == 0.0f) && art::engine::min(r, g, b) >= 0.f) {
                float h, s, v;
                Color::rgb2hsv(r, g, b, h, s, v);
                s *= 0.99f;
                Color::hsv2rgb(h, s, v, rgb->r(y, x), rgb->g(y, x),
                               rgb->b(y, x));
            }
        }
    }
}

void dcpProfile(Imagefloat *img, DCPProfile *dcp,
                const DCPProfile::ApplyState *as, bool multithread)
{
    if (dcp && as) {
        img->setMode(Imagefloat::Mode::RGB, multithread);

        const int H = img->getHeight();
        const int W = img->getWidth();
#ifdef _OPENMP
#pragma omp parallel for if (multithread)
#endif
        for (int y = 0; y < H; ++y) {
            float *r = img->r(y);
            float *g = img->g(y);
            float *b = img->b(y);
            dcp->step2ApplyTile(r, g, b, W, 1, 1, *as);
        }
    }
}

} // namespace

//%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%

double ImProcFunctions::getAutoDistor(const Glib::ustring &fname,
                                      int thumb_size)
{
    if (fname != "") {
        int w_raw = -1, h_raw = thumb_size;
        int w_thumb = -1, h_thumb = thumb_size;

        eSensorType sensorType = art::engine::ST_NONE;
        Thumbnail *thumb = art::engine::Thumbnail::loadQuickFromRaw(
            fname, sensorType, w_thumb, h_thumb, 1, FALSE);

        if (!thumb) {
            return 0.0;
        }

        Thumbnail *raw = art::engine::Thumbnail::loadFromRaw(
            fname, sensorType, w_raw, h_raw, 1, 1.0, FALSE);

        if (!raw) {
            delete thumb;
            return 0.0;
        }

        if (h_thumb != h_raw) {
            delete thumb;
            delete raw;
            return 0.0;
        }

        int width;

        if (w_thumb > w_raw) {
            width = w_raw;
        } else {
            width = w_thumb;
        }

        unsigned char *thumbGray;
        unsigned char *rawGray;
        thumbGray = thumb->getGrayscaleHistEQ(width);
        rawGray = raw->getGrayscaleHistEQ(width);

        if (!thumbGray || !rawGray) {
            if (thumbGray) {
                delete thumbGray;
            }

            if (rawGray) {
                delete rawGray;
            }

            delete thumb;
            delete raw;
            return 0.0;
        }

        double dist_amount;
        int dist_result =
            calcDistortion(thumbGray, rawGray, width, h_thumb, 1, dist_amount);

        if (dist_result == -1) { // not enough features found, try increasing
                                 // max. number of features by factor 4
            calcDistortion(thumbGray, rawGray, width, h_thumb, 4, dist_amount);
        }

        delete[] thumbGray;
        delete[] rawGray;
        delete thumb;
        delete raw;
        return dist_amount;
    } else {
        return 0.0;
    }
}

void ImProcFunctions::rgb2lab(Imagefloat &src, LabImage &dst,
                              const Glib::ustring &workingSpace)
{
    src.assignColorSpace(workingSpace);
    src.toLab(dst, true);
}

void ImProcFunctions::lab2rgb(const LabImage &src, Imagefloat &dst,
                              const Glib::ustring &workingSpace)
{
    dst.assignColorSpace(workingSpace);
    dst.assignMode(Imagefloat::Mode::RGB);

    TMatrix wiprof =
        ICCStore::getInstance()->workingSpaceInverseMatrix(workingSpace);
    const float wip[3][3] = {
        {static_cast<float>(wiprof[0][0]), static_cast<float>(wiprof[0][1]),
         static_cast<float>(wiprof[0][2])},
        {static_cast<float>(wiprof[1][0]), static_cast<float>(wiprof[1][1]),
         static_cast<float>(wiprof[1][2])},
        {static_cast<float>(wiprof[2][0]), static_cast<float>(wiprof[2][1]),
         static_cast<float>(wiprof[2][2])}};

    const int W = dst.getWidth();
    const int H = dst.getHeight();
#ifdef ART_SIMD
    vfloat wipv[3][3];

    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) {
            wipv[i][j] = F2V(wiprof[i][j]);
        }
    }

#endif

#ifdef _OPENMP
#pragma omp parallel for schedule(dynamic, 16)
#endif

    for (int i = 0; i < H; i++) {
        int j = 0;
#ifdef ART_SIMD

        for (; j < W - 3; j += 4) {
            vfloat X, Y, Z;
            vfloat R, G, B;
            Color::Lab2XYZ(LVFU(src.L[i][j]), LVFU(src.a[i][j]),
                           LVFU(src.b[i][j]), X, Y, Z);
            Color::xyz2rgb(X, Y, Z, R, G, B, wipv);
            STVFU(dst.r(i, j), R);
            STVFU(dst.g(i, j), G);
            STVFU(dst.b(i, j), B);
        }

#endif

        for (; j < W; j++) {
            float X, Y, Z;
            Color::Lab2XYZ(src.L[i][j], src.a[i][j], src.b[i][j], X, Y, Z);
            Color::xyz2rgb(X, Y, Z, dst.r(i, j), dst.g(i, j), dst.b(i, j), wip);
        }
    }
}

//%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%%

void ImProcFunctions::setViewport(int ox, int oy, int fw, int fh)
{
    offset_x = ox;
    offset_y = oy;
    full_width = fw;
    full_height = fh;
}

void ImProcFunctions::setOutputHistograms(LUTu *histToneCurve, LUTu *histCCurve,
                                          LUTu *histLCurve)
{
    this->histToneCurve = histToneCurve;
    this->histCCurve = histCCurve;
    this->histLCurve = histLCurve;
}

void ImProcFunctions::setShowSharpeningMask(bool yes)
{
    show_sharpening_mask = yes;
}

namespace {

constexpr int NUM_PIPELINE_STEPS = 23;

} // namespace

void ImProcFunctions::setProgressListener(ProgressListener *pl,
                                          int num_previews)
{
    plistener = pl;
    progress_step = 0;
    progress_end = NUM_PIPELINE_STEPS * std::max(num_previews, 1);
    if (plistener) {
        plistener->setProgressStr("PROGRESSBAR_PROCESSING");
        plistener->setProgress(0);
    }
}

template <class Ret, class Method>
Ret ImProcFunctions::apply(const char *name, Method op, Imagefloat *img, bool can_skip_sync)
{
    // between tools nothing is in flight: safe place to abandon the update
    throwIfAborted();

    if (plistener) {
        float percent = float(++progress_step) / float(progress_end);
        plistener->setProgress(percent);
    }

    /* Every stage tool goes through here, which makes this the one place that
     * cannot be forgotten.  Conservative on purpose: unless the tool is known
     * to have a GPU path, assume it reads and writes the CPU planes directly,
     * and bring the pixels back first.  */
    if (!can_skip_sync && !gpu::hasFullGPUStage(name)) {
        img->syncCpuForWrite();
    }

    ART_PROFILE_SCOPE(name);
    return (this->*op)(img);
}

// The STAGE_0 tools work on the whole image: with one of them enabled, a crop
// must not restrict their input
bool ImProcFunctions::stage0NeedsFullImage()
{
    return params->dehaze.enabled || params->drcompression.enabled;
}

/**
 * One tool (or one piece of glue between tools) of the STAGE_1..STAGE_3
 * pipeline.  The order of the list is the order of execution.
 *
 * run:   runs the step, returns true if the pipeline must stop after it
 * honor: whether the step is skipped once a tool of the same stage has asked
 *        to stop (steps that always ran in the old per-stage code do not)
 * own:   copies to `dst` the ProcParams section(s) the step reads.  A section
 *        that no step owns (icm, crop, ...) is treated as "affects
 *        everything" by the stage cache, so a step must list everything
 *        besides the sections shared with other steps that it reads.
 */
struct ImProcFunctions::StepDesc {
    Stage stage;
    const char *name;
    bool honor;
    bool (*run)(ImProcFunctions &, Imagefloat *);
    void (*own)(const ProcParams &, ProcParams &);
};

const std::vector<ImProcFunctions::StepDesc> &ImProcFunctions::steps()
{
#define RUN_(op, s) \
    [](ImProcFunctions &f, Imagefloat *img) { \
        f.apply<void>(#op, &ImProcFunctions::op, img, s); \
        return false; \
    }
#define RUN_s_(op, s) \
    [](ImProcFunctions &f, Imagefloat *img) { \
        return f.apply<bool>(#op, &ImProcFunctions::op, img, s); \
    }
#define OWN_(...) \
    [](const ProcParams &src, ProcParams &dst) { \
        __VA_ARGS__; \
    }
#define SEC_(sec) dst.sec = src.sec
    using S = Stage;
    static const std::vector<StepDesc> ret = {
        // STAGE_1
        {S::STAGE_1, "channelMixer", false,
         RUN_(channelMixer, !f.params->chmixer.enabled), OWN_(SEC_(chmixer))},
        {S::STAGE_1, "exposure", false,
         RUN_(exposure, !f.params->exposure.enabled), OWN_(SEC_(exposure))},
        {S::STAGE_1, "hslEqualizer", false,
         RUN_(hslEqualizer, !f.params->hsl.enabled), OWN_(SEC_(hsl))},
        {S::STAGE_1, "toneEqualizer", false,
         RUN_s_(toneEqualizer, !f.params->toneEqualizer.enabled),
         OWN_(SEC_(toneEqualizer))},
        {S::STAGE_1, "proPhotoBlue", false,
         [](ImProcFunctions &f, Imagefloat *img) {
             if (f.params->icm.workingProfile == "ProPhoto") {
                 img->syncCpuForWrite(); // funnel bypass: CPU-only free function
                 proPhotoBlue(img, f.multiThread);
             }
             return false;
         },
         OWN_()},
        // STAGE_2
        {S::STAGE_2, "dcpProfileEarly", false,
         [](ImProcFunctions &f, Imagefloat *img) {
             if (f.params->icm.dcp_look_early && f.needsDCPProfile()) {
                 img->syncCpuForWrite(); // funnel bypass: CPU-only free function
                 dcpProfile(img, f.dcpProf, f.dcpApplyState, f.multiThread);
             }
             return false;
         },
         OWN_()},
        {S::STAGE_2, "sharpening", false,
         [](ImProcFunctions &f, Imagefloat *img) {
             if (f.cur_pipeline == Pipeline::OUTPUT ||
                 f.cur_pipeline == Pipeline::PREVIEW) {
                 return f.apply<bool>("sharpening",
                                      &ImProcFunctions::sharpening,
                                      img, !f.params->sharpening.enabled);
             }
             return false;
         },
         OWN_(SEC_(sharpening))},
        {S::STAGE_2, "impulsedenoise", true,
         [](ImProcFunctions &f, Imagefloat *img) {
             if (f.cur_pipeline == Pipeline::OUTPUT ||
                 f.cur_pipeline == Pipeline::PREVIEW) {
                 f.apply<void>("impulsedenoise",
                               &ImProcFunctions::impulsedenoise, img,
                               !f.params->impulseDenoise.enabled);
             }
             return false;
         },
         OWN_(SEC_(impulseDenoise))},
        {S::STAGE_2, "defringe", true,
         [](ImProcFunctions &f, Imagefloat *img) {
             if (f.cur_pipeline == Pipeline::OUTPUT ||
                 f.cur_pipeline == Pipeline::PREVIEW) {
                 f.apply<void>("defringe", &ImProcFunctions::defringe, img,
                               !f.params->defringe.enabled);
             }
             return false;
         },
         OWN_(SEC_(defringe))},
        {S::STAGE_2, "colorCorrection", true,
         RUN_s_(colorCorrection, !f.params->colorcorrection.enabled),
         OWN_(SEC_(colorcorrection))},
        {S::STAGE_2, "guidedSmoothing", true,
         RUN_s_(guidedSmoothing, !f.params->smoothing.enabled),
         OWN_(SEC_(smoothing))},
        // STAGE_3
        {S::STAGE_3, "creativeGradients", false,
         RUN_(creativeGradients,
              !(f.needsGradient() || f.needsPCVignetting())),
         OWN_(SEC_(gradient); SEC_(pcvignette))},
        {S::STAGE_3, "textureBoost", true,
         RUN_s_(textureBoost, !f.params->textureBoost.enabled),
         OWN_(SEC_(textureBoost))},
        {S::STAGE_3, "filmGrain", true,
         RUN_(filmGrain, !f.params->grain.enabled), OWN_(SEC_(grain))},
        {S::STAGE_3, "logEncoding", true,
         RUN_(logEncoding, !f.params->logenc.enabled), OWN_(SEC_(logenc))},
        {S::STAGE_3, "saturationVibrance", true,
         RUN_(saturationVibrance, !f.params->saturation.enabled),
         OWN_(SEC_(saturation))},
        {S::STAGE_3, "dcpProfileLate", true,
         [](ImProcFunctions &f, Imagefloat *img) {
             if (!f.params->icm.dcp_look_early && f.needsDCPProfile()) {
                 img->syncCpuForWrite(); // funnel bypass
                 dcpProfile(img, f.dcpProf, f.dcpApplyState, f.multiThread);
             }
             return false;
         },
         OWN_()},
        // the two filmSimulation steps and toneCurve read each other's
        // ordering parameter (filmSimulation.after_tone_curve)
        {S::STAGE_3, "filmSimulationBefore", true,
         [](ImProcFunctions &f, Imagefloat *img) {
             if (!f.params->filmSimulation.after_tone_curve) {
                 f.apply<void>("filmSimulation",
                               &ImProcFunctions::filmSimulation, img,
                               !f.params->filmSimulation.enabled);
             }
             return false;
         },
         OWN_(SEC_(filmSimulation))},
        {S::STAGE_3, "toneCurve", true,
         RUN_(toneCurve, !f.params->toneCurve.enabled), OWN_(SEC_(toneCurve))},
        {S::STAGE_3, "filmSimulationAfter", true,
         [](ImProcFunctions &f, Imagefloat *img) {
             if (f.params->filmSimulation.after_tone_curve) {
                 f.apply<void>("filmSimulation",
                               &ImProcFunctions::filmSimulation, img,
                               !f.params->filmSimulation.enabled);
             }
             return false;
         },
         OWN_(SEC_(filmSimulation))},
        {S::STAGE_3, "rgbCurves", true,
         RUN_(rgbCurves, !f.params->rgbCurves.enabled), OWN_(SEC_(rgbCurves))},
        {S::STAGE_3, "labAdjustments", true,
         RUN_(labAdjustments, !f.params->labCurve.enabled),
         OWN_(SEC_(labCurve))},
        {S::STAGE_3, "softLight", true,
         RUN_(softLight, !f.params->softlight.enabled),
         OWN_(SEC_(softlight))},
        {S::STAGE_3, "localContrast", true,
         RUN_s_(localContrast, !f.params->localContrast.enabled),
         OWN_(SEC_(localContrast))},
        {S::STAGE_3, "blackAndWhite", true,
         RUN_(blackAndWhite, !f.params->blackwhite.enabled),
         OWN_(SEC_(blackwhite))},
        {S::STAGE_3, "prsharpening", false,
         [](ImProcFunctions &f, Imagefloat *img) {
             if (f.cur_pipeline == Pipeline::PREVIEW &&
                 f.params->prsharpening.enabled) {
                 double s = f.scale;
                 int fw = f.full_width * s, fh = f.full_height * s;
                 int imw, imh;
                 double s2 = f.resizeScale(f.params, fw, fh, imw, imh);
                 f.scale = std::max(s * s2, 1.0);
                 f.apply<bool>("prsharpening", &ImProcFunctions::prsharpening,
                               img, false);
                 f.scale = s;
             }
             return false;
         },
         OWN_(SEC_(prsharpening); SEC_(resize))},
    };
#undef SEC_
#undef OWN_
#undef RUN_s_
#undef RUN_
    return ret;
}

int ImProcFunctions::numSteps()
{
    return steps().size();
}

int ImProcFunctions::stageBegin(Stage stage)
{
    const auto &st = steps();
    for (size_t i = 0; i < st.size(); ++i) {
        if (st[i].stage == stage) {
            return i;
        }
    }
    // STAGE_0 has no steps; nothing follows STAGE_3
    return stage == Stage::STAGE_0 ? 0 : st.size();
}

ImProcFunctions::Stage ImProcFunctions::stepStage(int step)
{
    return steps()[step].stage;
}

const char *ImProcFunctions::stepName(int step)
{
    return steps()[step].name;
}

void ImProcFunctions::copyStepParams(int step, const ProcParams &src,
                                     ProcParams &dst)
{
    steps()[step].own(src, dst);
}

bool ImProcFunctions::processSteps(int first, int last, Imagefloat *img,
                                   StopState &stop)
{
    const auto &st = steps();
    last = std::min<int>(last, st.size());
    for (int i = first; i < last; ++i) {
        const auto &s = st[i];
        if (int(s.stage) != stop.stage) {
            // the "stop" asked by an earlier stage skips everything after it
            stop.prev = stop.prev || stop.cur;
            stop.cur = false;
            stop.stage = int(s.stage);
            if (s.stage == Stage::STAGE_2) {
                linked_mask_mgr().init(*params);
            }
        }
        if (stop.prev || (s.honor && stop.cur)) {
            continue;
        }
        if (s.run(*this, img)) {
            stop.cur = true;
        }
    }
    return stop.any();
}

bool ImProcFunctions::process(Stage stage, Imagefloat *img)
{
    bool stop = false;

#define STEP_(op, s) apply<void>(#op, &ImProcFunctions::op, img, s)

    switch (stage) {
    // a tool added to STAGE_0 must also be added to stage0NeedsFullImage()
    case Stage::STAGE_0:
        STEP_(dehaze, !params->dehaze.enabled);
        STEP_(dynamicRangeCompression, !params->drcompression.enabled);
        break;
    default: {
        StopState st;
        processSteps(stageBegin(stage),
                     stage == Stage::STAGE_3 ? numSteps()
                                             : stageBegin(Stage(int(stage) + 1)),
                     img, st);
        stop = st.cur;
        break;
    }
    }
    return stop;
}

int ImProcFunctions::setDeltaEData(art::utils::EditUniqueID id, double x,
                                   double y, int size)
{
    deltaE.size = size;
    deltaE.ok = false;
    deltaE.x = x;
    deltaE.y = y;
    deltaE.L = 0;
    deltaE.C = 0;
    deltaE.H = 0;

    switch (id) {
    case art::utils::EUID_Masks_DE1:
        return LUMINANCECURVE | M_LUMACURVE;
    case art::utils::EUID_Masks_DE2:
        return DISPLAY;
    case art::utils::EUID_Masks_DE3:
        return LUMINANCECURVE | M_LUMACURVE;
    case art::utils::EUID_Masks_DE4:
        return DISPLAY;
    default:
        return 0;
    }
}

bool ImProcFunctions::needsDCPProfile()
{
    return dcpProf && dcpApplyState && dcpProf->needStep2(*dcpApplyState);
}

}} // namespace art::engine
