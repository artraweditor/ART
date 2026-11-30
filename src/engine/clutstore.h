/** -*- C++ -*-
 *
 *  This file is part of ART
 *
 *  Copyright (c) 2018-2026 Alberto Griggio <alberto.griggio@gmail.com>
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

#pragma once

#include <cstdint>
#include <memory>

#include <glibmm.h>

#include "alignedbuffer.h"
#include "array2D.h"
#include "cache.h"
#include "clutparams.h"
#include "iccstore.h"
#include "imagefloat.h"
#include "noncopyable.h"

#ifdef ART_USE_OCIO
#include <OpenColorIO/OpenColorIO.h>
namespace OCIO = OCIO_NAMESPACE;
#include "extclut.h"
#endif // ART_USE_OCIO

#include "ctl.h"

namespace art { namespace engine {

class HaldCLUT final: public NonCopyable {
public:
    HaldCLUT();
    ~HaldCLUT();

    bool load(const Glib::ustring &filename);

    explicit operator bool() const;

    Glib::ustring getFilename() const;
    Glib::ustring getProfile() const;

    void getRGB(float strength, std::size_t line_size, const float *r,
                const float *g, const float *b, float *out_rgbx) const;

private:
    AlignedBuffer<std::uint16_t> clut_image;
    unsigned int clut_level;
    float flevel_minus_one;
    float flevel_minus_two;
    Glib::ustring clut_filename;
    Glib::ustring clut_profile;
};

class CLUTStore final: public NonCopyable {
public:
    static CLUTStore &getInstance();

    std::shared_ptr<HaldCLUT> getHaldClut(const Glib::ustring &filename) const;
#ifdef ART_USE_OCIO
    OCIO::ConstProcessorRcPtr getOCIOLut(const Glib::ustring &filename) const;
    ExternalLUT3D getExternalLut(const Glib::ustring &filename) const;
#endif // ART_USE_OCIO
#ifdef ART_USE_CTL
    std::pair<std::shared_ptr<Ctl::Interpreter>,
              std::vector<Ctl::FunctionCallPtr>>
    getCTLLut(const Glib::ustring &filename, int num_threads, int &chunk_size,
              CLUTParamDescriptorList &params, Glib::ustring &colorspace,
              int &lut_dim) const;
    float CTL_shaper(float a, bool inv);
#endif // ART_USE_CTL

    void clearCache();

    struct CLUTName {
        Glib::ustring name;
        int order;
        CLUTName(const Glib::ustring &n, int o = -1): name(n), order(o) {}
        bool operator<(const CLUTName &o) const
        {
            if (order == o.order) {
                return name < o.name;
            } else {
                return (order >= 0) && (o.order < 0 || order <= o.order);
            }
        }

        operator Glib::ustring() const { return name; }
        bool ok() const { return !name.empty(); }
    };
    static CLUTName getClutDisplayName(const Glib::ustring &filename);

    /// Read the metadata (description, author, license) of a CTL script or
    /// external 3dLUT. Returns true if at least one field is present
    static bool getMetadata(const Glib::ustring &filename, CLUTMetadata &out);

    static void splitClutFilename(const Glib::ustring &filename,
                                  Glib::ustring &name, Glib::ustring &extension,
                                  Glib::ustring &profile_name);

private:
    CLUTStore();

    mutable Cache<Glib::ustring, std::shared_ptr<HaldCLUT>> cache;
#ifdef ART_USE_OCIO
    typedef std::pair<OCIO::ConstProcessorRcPtr, std::string> OCIOCacheEntry;
    mutable Cache<Glib::ustring, OCIOCacheEntry> ocio_cache_;
#endif // ART_USE_OCIO

    mutable art::utils::MyMutex mutex_;
};

class CLUTApplication {
public:
    enum class Quality { LOW = 20, MEDIUM = 30, HIGH = 50, HIGHEST = 0 };
    CLUTApplication(const Glib::ustring &clut_filename,
                    const Glib::ustring &working_profile = "",
                    float strength = 1.f, int num_threads = 1,
                    bool guide_available = false);
    /// guides: see guidesMask(); must be given (with the size of img, and
    /// with all the planes in guidesMask()) iff wantsGuide()
    void operator()(Imagefloat *img, const CTLGuideSet *guides = nullptr);
    /// guide_rows: W values for each plane, indexed by CTLGuide (see
    /// CTLGuideSet::rows); the ones in guidesMask() must be given iff
    /// wantsGuide()
    void apply(int thread_id, int W, float *r, float *g, float *b,
               const float *const *guide_rows = nullptr);
    operator bool() const { return ok_; }

    CLUTParamDescriptorList get_param_descriptors() const;
    bool set_param_values(const CLUTParamValueMap &values,
                          Quality q = Quality::HIGH);

    bool set_num_threads(int num_threads);

    /// true if the script takes guides (planes in the working profile, see
    /// ctl.cc). Callers must then provide them to apply() and fillPipette().
    /// Such scripts can only be loaded if the application was created with
    /// guide_available == true
    bool wantsGuide() const;
    /// the guides taken by the script, as a bit mask of ctl_guide_bit(); 0
    /// if wantsGuide() is false
    unsigned guidesMask() const;

    /// true if the script supports pipettes (see @ART-pipette)
    bool hasPipette() const;
    /// Compute the pipette values for W pixels: r, g, b are the input pixels
    /// (in the working profile, 0..65535 range) and are overwritten by the
    /// positions in the curve curve_id (0..1, -1 for unused channels)
    bool fillPipette(int thread_id, int curve_id, int W, float *r, float *g,
                     float *b, const float *const *guide_rows = nullptr);

    static CLUTParamDescriptorList
    get_param_descriptors(const Glib::ustring &filename);

protected:
    void init(int num_threads);
    void do_apply(int W, float *r, float *g, float *b);
    Glib::ustring clut_filename_;
    Glib::ustring working_profile_;
    bool ok_;
    bool guide_available_;
    bool clut_and_working_profiles_are_same_;
    int num_threads_;
    float strength_;
    std::shared_ptr<HaldCLUT> hald_clut_;
    TMatrix wprof_;
    TMatrix wiprof_;
    TMatrix xyz2clut_;
    TMatrix clut2xyz_;
#ifdef ART_SIMD
    vfloat v_work2xyz_[3][3] ALIGNED16;
    vfloat v_xyz2clut_[3][3] ALIGNED16;
    vfloat v_clut2xyz_[3][3] ALIGNED16;
    vfloat v_xyz2work_[3][3] ALIGNED16;
#endif // ART_SIMD

#ifdef ART_USE_OCIO
    bool OCIO_init();
    bool extlut_init();
    void OCIO_apply(int W, float *r, float *g, float *b);

    OCIO::ConstCPUProcessorRcPtr ocio_processor_;
    ExternalLUT3D ext_lut_;
#endif // ART_USE_OCIO

#ifdef ART_USE_CTL
    bool CTL_init(int num_threads);
    void CTL_apply(int thread_id, int W, float *r, float *g, float *b,
                   const float *const *guide_rows);
    CTLApplication ctl_;
#endif // ART_USE_CTL

#if defined ART_USE_OCIO || defined ART_USE_CTL
    void init_matrices(const Glib::ustring &lut_profile);

    float conv_[3][3];
    float iconv_[3][3];
#endif
};

#ifdef ART_USE_OCIO

class OCIOInputProfile: public CLUTApplication {
public:
    OCIOInputProfile(const Glib::ustring &clut_filename,
                     const Glib::ustring &working_profile = "",
                     int num_threads = 1);
};

#endif // ART_USE_OCIO

}} // namespace art::engine
