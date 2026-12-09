/* -*- C++ -*-
 *  This file is part of ART.
 *
 *  Copyright (c) 2004-2010 Gabor Horvath <hgabor@rawtherapee.com>
 *  Copyright (c) 2017-2026 Alberto Griggio <alberto.griggio@gmail.com>
 *
 *  ART is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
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
#include "dcrop.h"
#include "curves.h"
#include "mytime.h"
#include "pipelineprofile.h"
#include "refreshmap.h"
#include "rt_math.h"

#include <cstdlib>
#include <iostream>

namespace art { namespace engine {


namespace {

// "ceil" rounding
template <typename T> constexpr T skips(T a, T b)
{
    return a / b + static_cast<bool>(a % b);
}

} // namespace



extern const Settings *settings;

Crop::Crop(ImProcCoordinator *parent, art::gui::EditDataProvider *editDataProvider,
           bool isDetailWindow)
    : PipetteBuffer(editDataProvider), origCrop(nullptr), spotCrop(nullptr),
      denoiseCrop(nullptr), cropImg(nullptr), transCrop(nullptr),
      updating(false), newUpdatePending(false), skip(10), cropx(0), cropy(0),
      cropw(-1), croph(-1), trafx(0), trafy(0), trafw(-1), trafh(-1),
      rqcropx(0), rqcropy(0), rqcropw(-1), rqcroph(-1), borderRequested(32),
      upperBorder(0), leftBorder(0), cropAllocated(false),
      cropImageListener(nullptr), parent(parent), isDetailWindow(isDetailWindow)
{
    parent->crops.push_back(this);
}

Crop::~Crop()
{

    art::utils::MyMutex::MyLock cropLock(cropMutex);

    std::vector<Crop *>::iterator i =
        std::find(parent->crops.begin(), parent->crops.end(), this);

    if (i != parent->crops.end()) {
        parent->crops.erase(i);
    }

    art::utils::MyMutex::MyLock processingLock(parent->mProcessing);
    freeAll();
}

// void Crop::destroy()
// {
//     MyMutex::MyLock lock(cropMutex);
//     MyMutex::MyLock processingLock(parent->mProcessing);
//     freeAll();
// }

void Crop::setListener(DetailedCropListener *il)
{
    // We can make reads in the IF, because the mProcessing lock is only needed
    // for change
    if (cropImageListener != il) {
        art::utils::MyMutex::MyLock lock(cropMutex);
        cropImageListener = il;
    }
}

art::utils::EditUniqueID Crop::getCurrEditID()
{
    art::gui::EditSubscriber *subscriber =
        PipetteBuffer::dataProvider
            ? PipetteBuffer::dataProvider->getCurrSubscriber()
            : nullptr;
    return subscriber ? subscriber->getEditID() : art::utils::EUID_None;
}

/*
 * Delete the edit image buffer if there's no subscriber anymore.
 * If allocation has to be done, it is deferred to Crop::update
 */
void Crop::setEditSubscriber(art::gui::EditSubscriber *newSubscriber)
{
    art::utils::MyMutex::MyLock lock(cropMutex);

    // At this point, editCrop.dataProvider->currSubscriber is the old
    // subscriber
    art::gui::EditSubscriber *oldSubscriber =
        PipetteBuffer::dataProvider
            ? PipetteBuffer::dataProvider->getCurrSubscriber()
            : nullptr;

    if (newSubscriber == nullptr ||
        (oldSubscriber != nullptr &&
         oldSubscriber->getPipetteBufferType() !=
             newSubscriber->getPipetteBufferType())) {
        if (PipetteBuffer::imgFloatBuffer != nullptr) {
            delete PipetteBuffer::imgFloatBuffer;
            PipetteBuffer::imgFloatBuffer = nullptr;
        }

        if (PipetteBuffer::LabBuffer != nullptr) {
            delete PipetteBuffer::LabBuffer;
            PipetteBuffer::LabBuffer = nullptr;
        }

        if (PipetteBuffer::singlePlaneBuffer.getWidth() != -1) {
            PipetteBuffer::singlePlaneBuffer.flushData();
        }
    }

    // If oldSubscriber == NULL && newSubscriber != NULL &&
    // newSubscriber->getEditingType() == ET_PIPETTE-> the image will be
    // allocated when necessary
}

bool Crop::hasListener()
{
    art::utils::MyMutex::MyLock cropLock(cropMutex);
    return cropImageListener;
}

namespace {

// Crop::update() acts on these bits only
constexpr int CROP_STAGES = M_RGBCURVE | M_LUMACURVE | M_LUMINANCE | M_COLOR;
constexpr int CROP_ALL =
    M_INIT | M_LINDENOISE | M_SPOT | M_HDR | CROP_STAGES;

} // namespace

void Crop::setIncremental(bool yes)
{
    art::utils::MyMutex::MyLock cropLock(cropMutex);
    incremental_ = yes;
    accumTodo_ = 0;
    lastParams_.reset();
    haveGeom_ = false;
}


void Crop::waitIdle()
{
    // fullUpdate() holds mProcessing for all its duration
    art::utils::MyMutex::MyLock processingLock(parent->mProcessing);
    art::utils::MyMutex::MyLock cropLock(cropMutex);
}


void Crop::noteChange(int todo)
{
    art::utils::MyMutex::MyLock cropLock(cropMutex);
    if (incremental_) {
        accumTodo_ |= todo;
    }
}


void Crop::update(int todo)
{
    art::utils::MyMutex::MyLock cropLock(cropMutex);

    if (incremental_) {
        // what changed since the last update: the processor's changes, and
        // what the params say
        todo |= accumTodo_;
        accumTodo_ = 0;
        if (lastParams_) {
            todo = refineEarlyTodo(*lastParams_, parent->params, todo);
        }
        // not valid again until the update is over
        const std::unique_ptr<ProcParams> last(std::move(lastParams_));
        if (settings->verbose > 1 || getenv("ART_STAGE_CACHE_TRACE")) {
            std::cerr << "Crop: todo=0x" << std::hex << todo << std::dec
                      << (last ? "" : " (no previous params)") << std::endl;
        }
    }

    // redo whatever an abandoned update left unfinished
    todo |= pendingTodo_;
    pendingTodo_ = 0;

    const auto now = std::chrono::steady_clock::now();
    // see Settings::preview_abort_starve_ms
    const std::chrono::milliseconds starve(settings->preview_abort_starve_ms);
    const bool abortable = starve.count() > 0 && now - lastShown_ < starve;

    AbortScope abortScope(parent->ipf, abortable ? &parent->changeGen_ : nullptr);

    try {
        updateImpl(todo);
        lastShown_ = std::chrono::steady_clock::now();
        if (incremental_) {
            lastParams_.reset(new ProcParams(parent->params));
        }
    } catch (Cancelled &) {
        // Nothing of this update was shown (rgb2monitor is after the last
        // check), so the previous image stays up.
        pendingTodo_ |= restoreOnAbort_;
        if (settings->verbose) {
            std::cout << "crop update abandoned, redo 0x" << std::hex
                      << restoreOnAbort_ << std::dec << std::endl;
        }
    }
}

void Crop::updateImpl(int todo)
{
    ProcParams &params = parent->params;
    //       CropGUIListener* cropgl;

    // No need to update todo here, since it has already been changed in
    // ImprocCoordinator::updatePreviewImage, and Crop::update ask to do ALL
    // anyway

    // give possibility to the listener to modify crop window (as the full image
    // dimensions are already known at this point)
    int wx, wy, ww, wh, ws;
    const bool overrideWindow = cropImageListener;
    bool spotsDone = false;

    if (overrideWindow) {
        cropImageListener->getWindow(wx, wy, ww, wh, ws);
    }

    // re-allocate sub-images and arrays if their dimensions changed
    bool needsinitupdate = false;

    if (!overrideWindow) {
        needsinitupdate =
            setCropSizes(rqcropx, rqcropy, rqcropw, rqcroph, skip, true);
    } else {
        needsinitupdate =
            setCropSizes(wx, wy, ww, wh, ws, true); // this set skip=ws
    }

    if (incremental_) {
        // the contents of the buffers also depend on the position of the
        // window, not only on its size
        const Geometry g{cropx, cropy, cropw, croph, skip, leftBorder,
                         upperBorder};
        if (!haveGeom_ || g != lastGeom_) {
            needsinitupdate = true;
        }
        lastGeom_ = g;
        haveGeom_ = true;
    }

    // it something has been reallocated, all processing steps have to be
    // performed
    const bool full = needsinitupdate || (todo & M_HIGHQUAL);
    if (full) {
        todo = ALL;
    }
    if (todo & (M_INIT | M_LINDENOISE | M_SPOT | M_HDR | M_TRANSFORM)) {
        transformDone_ = false; // until the transform is redone
    }
    // what to redo if abandoned from here to the next phase() call: a
    // reallocation is only reported once, so then everything
    const auto phase = [&](int redo) {
        restoreOnAbort_ = full ? CROP_ALL : redo;
        parent->ipf.throwIfAborted();
    };

    // Tells to the ImProcFunctions' tool what is the preview scale, which may
    // lead to some simplifications
    parent->ipf.setScale(skip);
    parent->ipf.setPipeline(ImProcFunctions::Pipeline::PREVIEW);
    parent->ipf.setPipetteBuffer(this);
    parent->ipf.setViewport(0, 0, -1, -1);
    parent->ipf.setOutputHistograms(nullptr, nullptr, nullptr);
    parent->ipf.setShowSharpeningMask(parent->sharpMask);

    Imagefloat *baseCrop = origCrop;

    bool needstransform = parent->ipf.needsTransform();
    bool show_denoise =
        params.denoise.enabled && (skip == 1 || art::gui::options.denoiseZoomedOut);

    const auto invert_negative = [&](Imagefloat *img) -> bool {
        bool converted = false;
        if (params.filmNegative.enabled) {
            if (params.filmNegative.colorSpace ==
                FilmNegativeParams::ColorSpace::WORKING) {
                converted = true;
                parent->imgsrc->convertColorSpace(
                    img, params.icm, parent->currWB);
            }
            parent->ipf.filmNegativeProcess(img, img, params.filmNegative,
                                            params.raw, parent->imgsrc,
                                            parent->currWB);
        }
        return converted;
    };

    if (todo & M_INIT) {
        art::utils::MyMutex::MyLock lock(parent->minit); // Also used in improccoord

        int tr = getCoarseBitMask(params.coarse);

        if (!needsinitupdate) {
            setCropSizes(rqcropx, rqcropy, rqcropw, rqcroph, skip, true);
        }

        PreviewProps pp(trafx, trafy, trafw * skip, trafh * skip, skip);
        parent->imgsrc->getImage(parent->currWB, tr, origCrop, pp,
                                 params.exposure, params.raw);

        if (!invert_negative(origCrop)) {
            parent->imgsrc->convertColorSpace(
                origCrop, params.icm, parent->currWB);
        }
    }

    Imagefloat *hdr_base_crop = origCrop;

    phase((todo & (M_LINDENOISE | M_SPOT | M_HDR)) | CROP_STAGES);
    if (todo & M_LINDENOISE) {
        if (!denoiseCrop) {
            denoiseCrop =
                new Imagefloat(origCrop->getWidth(), origCrop->getHeight());
        }
        origCrop->copyTo(denoiseCrop);
        hdr_base_crop = denoiseCrop;
        baseCrop = denoiseCrop;

        if (show_denoise) {
            parent->ipf.denoiseComputeParams(parent->imgsrc, parent->currWB,
                                             parent->denoiseInfoStore,
                                             params.denoise);

            if ((!isDetailWindow) && parent->adnListener) {
                parent->adnListener->chromaChanged(
                    params.denoise.chrominance,
                    params.denoise.chrominanceRedGreen,
                    params.denoise.chrominanceBlueYellow);
            }

            parent->ipf.denoise(parent->imgsrc, parent->currWB, denoiseCrop,
                                params.denoise);

            if (parent->adnListener &&
                params.denoise.chrominanceMethod ==
                    DenoiseParams::ChrominanceMethod::AUTOMATIC) {
                parent->adnListener->chromaChanged(
                    params.denoise.chrominance,
                    params.denoise.chrominanceRedGreen,
                    params.denoise.chrominanceBlueYellow);
            }
        }
    } else if (denoiseCrop) {
        baseCrop = denoiseCrop;
    }

    // has to be called after setCropSizes! Tools prior to this point can't
    // handle the Edit mechanism, but that shouldn't be a problem.
    createBuffer(cropw, croph);

    int offset_x = cropx / skip;
    int offset_y = cropy / skip;
    int full_width = parent->getFullWidth() / skip;
    int full_height = parent->getFullHeight() / skip;
    parent->ipf.setViewport(offset_x, offset_y, full_width, full_height);

    // Apply Spot removal
    phase((todo & (M_SPOT | M_HDR)) | CROP_STAGES);
    if ((todo & M_SPOT) && !spotsDone) {
        if (params.spot.enabled) {
            if (!spotCrop) {
                spotCrop = new Imagefloat(cropw, croph);
            }
            baseCrop->copyTo(spotCrop);
            if (!params.spot.entries.empty()) {
                PreviewProps pp(trafx, trafy, trafw * skip, trafh * skip, skip);
                int tr = getCoarseBitMask(params.coarse);
                parent->ipf.removeSpots(
                    spotCrop, parent->imgsrc, params.spot.entries, pp,
                    parent->currWB, &params.icm, tr, &parent->denoiseInfoStore);
            }
        } else {
            if (spotCrop) {
                delete spotCrop;
                spotCrop = nullptr;
            }
        }
    }

    if (spotCrop) {
        baseCrop = spotCrop;
        hdr_base_crop = spotCrop;
    }

    std::unique_ptr<Imagefloat> drCompCrop;
    bool stop = false;

    phase((todo & M_HDR) | CROP_STAGES);
    if ((todo & M_HDR) && parent->ipf.stage0NeedsFullImage()) {
        // stage 0 may run in place on the shared input, which then has to be
        // fetched again
        restoreOnAbort_ = CROP_ALL;
        bool cache_f = false;
        Imagefloat *f = baseCrop;
        int fw = skips(parent->fw, skip);
        int fh = skips(parent->fh, skip);
        bool need_cropping = false;
        bool need_drcomp = true;

        if (trafx || trafy || trafw != fw || trafh != fh) {
            need_cropping = true;
            const bool copy_from_earlier_steps =
                params.denoise.enabled || params.spot.enabled;

            // drcompression needs to work on the full image. So here we get the full
            // image from imgsrc, and replace the denoised crop in case
            if (!copy_from_earlier_steps && skip == 1 &&
                parent->drcomp_11_dcrop_cache) {
                f = parent->drcomp_11_dcrop_cache;
                need_drcomp = false;
                stage0_stop_ = parent->stage0_stop_;
            } else {
                f = new Imagefloat(fw, fh, hdr_base_crop);
                drCompCrop.reset(f);
                PreviewProps pp(0, 0, parent->fw, parent->fh, skip);
                int tr = getCoarseBitMask(params.coarse);
                parent->imgsrc->getImage(parent->currWB, tr, f, pp,
                                         params.exposure, params.raw);
                if (!invert_negative(f)) {
                    parent->imgsrc->convertColorSpace(
                        f, params.icm, parent->currWB);
                }

                if (copy_from_earlier_steps) {
                    // copy the denoised crop
                    int oy = trafy / skip;
                    int ox = trafx / skip;
                    baseCrop->syncCpu();
#ifdef _OPENMP
#pragma omp parallel for
#endif

                    for (int y = 0; y < baseCrop->getHeight(); ++y) {
                        int dy = oy + y;

                        for (int x = 0; x < baseCrop->getWidth(); ++x) {
                            int dx = ox + x;
                            f->r(dy, dx) = baseCrop->r(y, x);
                            f->g(dy, dx) = baseCrop->g(y, x);
                            f->b(dy, dx) = baseCrop->b(y, x);
                        }
                    }
                } else if (skip == 1) {
                    cache_f = true;
                }
            }
        }

        if (need_drcomp) {
            stage0_stop_ =
                parent->ipf.process(ImProcFunctions::Stage::STAGE_0, f);
        }
        if (cache_f) {
            // cache this globally, but only once stage 0 has run on it: an
            // abandoned update must not leave a half-processed image there
            parent->drcomp_11_dcrop_cache = f;
            drCompCrop.release();
        }
        stop = stage0_stop_;

        // crop back to the size expected by the rest of the pipeline
        baseCrop = hdr_base_crop;
        if (need_cropping) {
            int oy = trafy / skip;
            int ox = trafx / skip;
            f->syncCpu();
#ifdef _OPENMP
#pragma omp parallel for
#endif
            for (int y = 0; y < trafh; ++y) {
                int cy = y + oy;

                for (int x = 0; x < trafw; ++x) {
                    int cx = x + ox;
                    baseCrop->r(y, x) = f->r(cy, cx);
                    baseCrop->g(y, x) = f->g(cy, cx);
                    baseCrop->b(y, x) = f->b(cy, cx);
                }
            }
            baseCrop->residency().invalidateGPU();
        } else {
            f->copyTo(baseCrop);
        }
    }

    // transform
    phase(CROP_STAGES);
    // An incremental crop keeps the result of the transform, which only
    // depends on the phases above (and on params that, if changed, are not
    // refined away, see refineEarlyTodo()).
    const bool redo_transform =
        !incremental_ || !transformDone_ ||
        (todo & (M_INIT | M_LINDENOISE | M_SPOT | M_HDR | M_TRANSFORM));
    if (needstransform) {
        if (!transCrop) {
            transCrop = new Imagefloat(cropw, croph, baseCrop);
        }

        if (redo_transform) {
            transformDone_ = false;
            parent->ipf.transform(
                baseCrop, transCrop, cropx / skip, cropy / skip, trafx / skip,
                trafy / skip, skips(parent->fw, skip), skips(parent->fh, skip),
                parent->getFullWidth(), parent->getFullHeight(),
                parent->imgsrc->getMetaData(),
                parent->imgsrc->getRotateDegree(), false);
        }

        baseCrop = transCrop;
    } else {
        if (transCrop) {
            delete transCrop;
        }

        transCrop = nullptr;
    }
    transformDone_ = true;

    // An abandoned run leaves the images it did not finish marked as such in
    // the cache, so only a reallocation has to be redone from the start.
    restoreOnAbort_ = full ? CROP_ALL : 0;
    // while a tool is being edited through the pipette buffer it must run
    // whenever its stage does: no skipping inside the stage
    stop = stages_->run(parent->ipf, params, todo, baseCrop, stop,
                        PipetteBuffer::getEditID() == art::utils::EUID_None);

    // all pipette buffer processing should be finished now
    PipetteBuffer::setReady();

    parent->ipf.rgb2monitor(stages_->final(), cropImg);

    if (cropImageListener) {
        // internal image in output color space for analysis
        procparams::ColorManagementParams icm = params.icm;
        if (srgbOutput_) {
            icm.outputProfile = "RTv2_sRGB";
            icm.outputIntent = RI_RELATIVE;
            icm.outputBPC = true;
        }
        Image8 *cropImgtrue =
            parent->ipf.rgb2out(stages_->final(), 0, 0, cropImg->getWidth(),
                                cropImg->getHeight(), icm, !srgbOutput_);

        int finalW = skips(rqcropw, skip);

        if (cropImg->getWidth() - leftBorder < finalW) {
            finalW = cropImg->getWidth() - leftBorder;
        }

        int finalH = skips(rqcroph, skip);

        if (cropImg->getHeight() - upperBorder < finalH) {
            finalH = cropImg->getHeight() - upperBorder;
        }

        Image8 *final = new Image8(finalW, finalH);
        Image8 *finaltrue = new Image8(finalW, finalH);

        const int cW = cropImg->getWidth();

        for (int i = 0; i < finalH; i++) {
            memcpy(final->data + 3 * i * finalW,
                   cropImg->data + 3 * (i + upperBorder) * cW + 3 * leftBorder,
                   3 * finalW);
            memcpy(finaltrue->data + 3 * i * finalW,
                   cropImgtrue->data + 3 * (i + upperBorder) * cW +
                       3 * leftBorder,
                   3 * finalW);
        }

        cropImageListener->setDetailedCrop(final, finaltrue, params.icm,
                                           params.crop, rqcropx, rqcropy,
                                           rqcropw, rqcroph, skip);
        delete final;
        delete finaltrue;
        delete cropImgtrue;
    }
}

void Crop::freeAll()
{

    if (cropAllocated) {
        if (origCrop) {
            delete origCrop;
            origCrop = nullptr;
        }

        if (transCrop) {
            delete transCrop;
            transCrop = nullptr;
        }

        if (spotCrop) {
            delete spotCrop;
            spotCrop = nullptr;
        }

        if (denoiseCrop) {
            delete denoiseCrop;
            denoiseCrop = nullptr;
        }

        stages_.reset();

        if (cropImg) {
            delete cropImg;
            cropImg = nullptr;
        }

        PipetteBuffer::flush();
    }

    cropAllocated = false;
}

namespace {

bool check_need_larger_crop_for_transform(int fw, int fh, int x, int y, int w,
                                          int h, const ProcParams &params,
                                          double &adjust)
{
    if (x == 0 && y == 0 && w == fw && h == fh) {
        return false;
    }

    if (params.perspective.enabled) {
        adjust = 1; // TODO -- ask PerspectiveCorrection the right value
        return true;
    } else if (params.lensProf.useDist && params.lensProf.needed()) {
        adjust = 0.15;
        return true;
    }

    return false;
}

} // namespace

/** @brief Handles crop's image buffer reallocation and trigger sizeChanged of
 * SizeListener[s] If the scale changes, this method will free all buffers and
 * reallocate ones of the new size. It will then tell to the SizeListener that
 * size has changed (sizeChanged)
 */
bool Crop::setCropSizes(int rcx, int rcy, int rcw, int rch, int skip,
                        bool internal)
{

    if (!internal) {
        cropMutex.lock();
    }

    bool changed = false;

    rqcropx = rcx;
    rqcropy = rcy;
    rqcropw = rcw;
    rqcroph = rch;

    // store and set requested crop size
    int rqx1 = LIM(rqcropx, 0, parent->fullw - 1);
    int rqy1 = LIM(rqcropy, 0, parent->fullh - 1);
    int rqx2 = rqx1 + rqcropw - 1;
    int rqy2 = rqy1 + rqcroph - 1;
    rqx2 = LIM(rqx2, 0, parent->fullw - 1);
    rqy2 = LIM(rqy2, 0, parent->fullh - 1);

    this->skip = skip;

    // add border, if possible
    int bx1 = rqx1 - skip * borderRequested;
    int by1 = rqy1 - skip * borderRequested;
    int bx2 = rqx2 + skip * borderRequested;
    int by2 = rqy2 + skip * borderRequested;
    // clip it to fit into image area
    bx1 = LIM(bx1, 0, parent->fullw - 1);
    by1 = LIM(by1, 0, parent->fullh - 1);
    bx2 = LIM(bx2, 0, parent->fullw - 1);
    by2 = LIM(by2, 0, parent->fullh - 1);
    int bw = bx2 - bx1 + 1;
    int bh = by2 - by1 + 1;

    // determine which part of the source image is required to compute the crop
    // rectangle
    int orx, ory, orw, orh;
    orx = bx1;
    ory = by1;
    orw = bw;
    orh = bh;

    parent->ipf.transCoord(parent->fw, parent->fh, bx1, by1, bw, bh, orx, ory,
                           orw, orh);

    double adjust = 0.f;
    if (check_need_larger_crop_for_transform(parent->fw, parent->fh, orx, ory,
                                             orw, orh, parent->params,
                                             adjust)) {
        // TODO - "adjust" is an estimate of the max distortion relative to the
        // image size. It is hardcoded to be 15% for lens distortion correction,
        // and 100% for perspective (because we don't know better yet -- ideally
        // this should be calculated)
        int dW = int(double(parent->fw) * adjust / 2); //(2 * skip));
        int dH = int(double(parent->fh) * adjust / 2); //(2 * skip));
        int x1 = orx - dW;
        int x2 = orx + orw + dW;
        int y1 = ory - dH;
        int y2 = ory + orh + dH;

        if (x1 < 0) {
            x2 += -x1;
            x1 = 0;
        }

        if (x2 > parent->fw) {
            x1 -= x2 - parent->fw;
            x2 = parent->fw;
        }

        if (y1 < 0) {
            y2 += -y1;
            y1 = 0;
        }

        if (y2 > parent->fh) {
            y1 -= y2 - parent->fh;
            y2 = parent->fh;
        }

        orx = max(x1, 0);
        ory = max(y1, 0);
        orw = min(x2 - x1, parent->fw - orx);
        orh = min(y2 - y1, parent->fh - ory);
    }

    leftBorder = skips(rqx1 - bx1, skip);
    upperBorder = skips(rqy1 - by1, skip);

    PreviewProps cp(orx, ory, orw, orh, skip);
    int orW, orH;
    parent->imgsrc->getSize(cp, orW, orH);

    trafx = orx;
    trafy = ory;

    int cw = skips(bw, skip);
    int ch = skips(bh, skip);

    art::utils::EditType editType = art::utils::ET_PIPETTE;

    if (const auto editProvider = PipetteBuffer::getDataProvider()) {
        if (const auto editSubscriber = editProvider->getCurrSubscriber()) {
            editType = editSubscriber->getEditingType();
        }
    }

    if (cw != cropw || ch != croph || orW != trafw || orH != trafh) {

        cropw = cw;
        croph = ch;
        trafw = orW;
        trafh = orH;

        if (!origCrop) {
            origCrop = new Imagefloat();
        }
        origCrop->allocate(trafw, trafh); // Resizing the buffer (optimization)

        // if transCrop doesn't exist yet, it'll be created where necessary
        if (transCrop) {
            transCrop->allocate(cropw, croph);
        }

        if (denoiseCrop) {
            denoiseCrop->allocate(cropw, croph);
        }

        stages_.reset(new StageCache());
        stages_->allocate(cropw, croph);

        if (!cropImg) {
            cropImg = new Image8();
        }
        cropImg->allocate(cropw, croph); // Resizing the buffer (optimization)

        if (editType == art::utils::ET_PIPETTE) {
            PipetteBuffer::resize(cropw, croph);
        } else if (PipetteBuffer::bufferCreated()) {
            PipetteBuffer::flush();
        }

        cropAllocated = true;

        changed = true;
    }

    origCrop->assignColorSpace(parent->params.icm.workingProfile);
    if (transCrop) {
        transCrop->assignColorSpace(parent->params.icm.workingProfile);
    }
    if (denoiseCrop) {
        denoiseCrop->assignColorSpace(parent->params.icm.workingProfile);
    }
    stages_->assignColorSpace(parent->params.icm.workingProfile);

    cropx = bx1;
    cropy = by1;

    if (!internal) {
        cropMutex.unlock();
    }

    return changed;
}

/** @brief Look out if a new thread has to be started to process the update
 *
 * @return If true, a new updating thread has to be created. If false, the
 * current updating thread will be used
 */
bool Crop::tryUpdate()
{
    bool needsNewThread = true;

    // whatever render of this crop is in flight is now stale
    parent->changeGen_.fetch_add(1, std::memory_order_acq_rel);

    if (updating) {
        // tells to the updater thread that a new update is pending
        newUpdatePending = true;
        // no need for a new thread, the current one will do the job
        needsNewThread = false;
    } else {
        // the crop is now being updated ...well, when fullUpdate will be called
        updating = true;
    }

    return needsNewThread;
}

/* @brief Handles Crop updating in its own thread
 *
 * This method will cycle updates as long as Crop::newUpdatePending will be
 * true. During the processing, intermediary update will be automatically
 * flushed by Crop::tryUpdate.
 *
 * This method is called when the visible part of the crop has changed (resize,
 * zoom, etc..), so it needs a full update
 */
void Crop::fullUpdate()
{
    art::utils::MyMutex::MyLock processingLock(parent->mProcessing);
    // parent->updaterThreadStart.lock();

    // parent->wait_not_running();
    // parent->set_updater_running(true);
    // if (parent->updaterRunning && parent->thread) {
    //     // Do NOT reset changes here, since in a long chain of events it will
    //     lead to chroma_scale not being updated,
    //     // causing Color::lab2rgb to return a black image on some opens
    //     //parent->changeSinceLast = 0;
    //     parent->thread->join();
    // }

    if (parent->plistener) {
        parent->plistener->setProgressState(true);
        parent->ipf.setProgressListener(parent->plistener, 1);
    }

    // If there are more update request, the following WHILE will collect it
    newUpdatePending = true;

    // Cache the pointer once: setTweakOperator()/unsetTweakOperator() mutate
    // parent->tweakOperator from the GUI thread with no locking at all, so it
    // could otherwise flip between the two checks below (across the update(ALL)
    // loop, which can take a while) and leave mTweak locked forever.
    TweakOperator *const tweakOperator = parent->tweakOperator;

    if (tweakOperator) {
        // mTweak stays locked until restoreParams() below: ImProcCoordinator::process()
        // takes the same lock around its own backup/tweak/restore sequence, so the
        // two can't race on the shared params/paramsBackup (they used to, causing a
        // heap-use-after-free when panning while the spot removal tool's edit mode
        // was active).
        parent->mTweak.lock();
        parent->backupParams();
        tweakOperator->tweakParams(parent->params);
    }
    PipelineTimeReport report;
    while (newUpdatePending) {
        newUpdatePending = false;
        // an incremental crop gets its changes from the processor
        update(incremental_ ? 0 : ALL);
    }
    if (tweakOperator) {
        parent->restoreParams();
        parent->mTweak.unlock();
    }

    updating = false; // end of crop update

    if (parent->plistener) {
        // the main preview only counts: the detail window is a side view
        // (parent->mProcessing is held, so previewTimes_ is ours)
        if (!isDetailWindow) {
            parent->previewTimes_ += report.times();
            if (!parent->previewTimes_.empty()) {
                parent->plistener->pipelineTimes(parent->previewTimes_);
            }
            parent->previewTimes_ = PipelineTimes();
        }
        parent->plistener->setProgressState(false);
    }

    // parent->set_updater_running(false);
    // parent->updaterThreadStart.unlock();
}

int Crop::get_skip()
{
    art::utils::MyMutex::MyLock lock(cropMutex);
    return skip;
}

int Crop::getLeftBorder()
{
    art::utils::MyMutex::MyLock lock(cropMutex);
    return leftBorder;
}

int Crop::getUpperBorder()
{
    art::utils::MyMutex::MyLock lock(cropMutex);
    return upperBorder;
}


} } // namespace art::engine
