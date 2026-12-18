/* -*- C++ -*-
 *
 *  This file is part of ART.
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

#include "command_dispatch.h"
#include "../clutparams.h"
#include "../clutstore.h"
#include "../imgiomanager.h"
#include "../profilestore.h"
#include "../thumbfile.h"
#include "../../utils/multilangmgr.h"
#include "../utils/version.h"
#include "../../gui/options.h"
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <glib.h>
#include <glibmm.h>
#include <stdexcept>

namespace art { namespace engine { namespace remote {

Glib::ustring abspath(const Glib::ustring &f, const std::string &cwd)
{
    char *p = g_canonicalize_filename(f.c_str(), cwd.empty() ? nullptr : cwd.c_str());
    Glib::ustring ret(p);
    g_free(p);
    return ret;
}


bool take_flag(Args &args, const Glib::ustring &name)
{
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (*it == name) {
            args.erase(it);
            return true;
        }
    }
    return false;
}


bool take_option(Args &args, const Glib::ustring &name, Glib::ustring &value)
{
    for (auto it = args.begin(); it != args.end(); ++it) {
        if (*it == name) {
            auto n = std::next(it);
            if (n == args.end()) {
                throw std::runtime_error("missing value for " + name);
            }
            value = *n;
            args.erase(it, n + 1);
            return true;
        }
    }
    return false;
}


bool parse_int(const Glib::ustring &s, int &out)
{
    if (s.empty()) {
        return false;
    }
    char *end = nullptr;
    errno = 0;
    long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || *end || errno == ERANGE ||
        v < INT_MIN || v > INT_MAX) {
        return false;
    }
    out = static_cast<int>(v);
    return true;
}


bool parse_double(const Glib::ustring &s, double &out)
{
    char *end = nullptr;
    out = g_ascii_strtod(s.c_str(), &end);
    return !s.empty() && !*end;
}


Dispatcher::Dispatcher(std::string help_hint): help_hint_(std::move(help_hint))
{
}


void Dispatcher::add(const std::string &name, VerbFn fn)
{
    verbs_.push_back({name, std::move(fn)});
}


void Dispatcher::run(CommandHost &host, const ReplyPtr &reply,
                     const std::string &cwd, const Args &args) const
{
    if (args.empty()) {
        reply->fail("missing command (" + help_hint_ + ")");
        return;
    }
    Context c{host, reply, cwd};
    Args a(args.begin() + 1, args.end());
    for (auto &v : verbs_) {
        if (args[0] == v.name) {
            try {
                v.fn(c, a);
            } catch (std::exception &e) {
                reply->fail(e.what());
            } catch (Glib::Error &e) {
                reply->fail(e.what());
            }
            return;
        }
    }
    reply->fail("unknown command: " + args[0]);
}


namespace {

namespace pp = procparams;

[[noreturn]] void no_image() { throw std::runtime_error("no image is open in the editor"); }

// run fn(target) on the active image once it is ready
void with_target(Context &c, std::function<void(CommandTarget &)> fn)
{
    if (!c.host.current()) {
        no_image();
    }
    c.host.whenReady(c.reply, std::move(fn));
}


void cmd_get_params(Context &c, Args &a)
{
    auto reply = c.reply;
    with_target(c, [reply](CommandTarget &t) {
        Glib::ustring txt;
        if (!t.getParamsText(txt)) {
            throw std::runtime_error("cannot read the parameters");
        }
        json::Value r = json::Value::object();
        r.set("params", txt);
        reply->ok(r);
    });
}


// the info text of a target is `key: value` lines; the keys of numbers and
// booleans are listed here, all the others are strings
json::Value info_to_json(const Glib::ustring &txt)
{
    static const char *const numbers[] = {
        "source_width", "source_height", "full_width", "full_height", "iso",
        "f_number", "focal_length_mm", "shutter_s", "exposure_compensation"};
    json::Value ret = json::Value::object();
    for (const Glib::ustring line : Glib::Regex::split_simple("\n", txt)) {
        const auto pos = line.find(": ");
        if (pos == Glib::ustring::npos) {
            continue;
        }
        const std::string key = line.substr(0, pos).raw();
        const Glib::ustring val = line.substr(pos + 2);
        bool is_num = false;
        for (auto n : numbers) {
            is_num = is_num || key == n;
        }
        double d;
        if (key == "is_raw") {
            ret.set(key, val == "true");
        } else if (is_num && parse_double(val, d)) {
            if (d == std::floor(d) && std::fabs(d) < 1e15) {
                ret.set(key, static_cast<long long>(d));
            } else {
                ret.set(key, d);
            }
        } else {
            ret.set(key, val);
        }
    }
    return ret;
}


void cmd_get_info(Context &c, Args &a)
{
    auto reply = c.reply;
    with_target(c, [reply](CommandTarget &t) {
        Glib::ustring txt;
        if (!t.getInfoText(txt)) {
            throw std::runtime_error("cannot read the image information");
        }
        reply->ok(info_to_json(txt));
    });
}


void cmd_get_metadata(Context &c, Args &a)
{
    const char *usage =
        "usage: get-metadata [--makernotes | --no-makernotes] [--edits | "
        "--no-edits]";
    int makernotes = -1;
    const bool yes = take_flag(a, "--makernotes");
    const bool no = take_flag(a, "--no-makernotes");
    const bool ed_yes = take_flag(a, "--edits");
    const bool ed_no = take_flag(a, "--no-edits");
    if (!a.empty() || (yes && no) || (ed_yes && ed_no)) {
        throw std::runtime_error(usage);
    }
    if (yes || no) {
        makernotes = yes ? 1 : 0;
    }
    const bool edits = !ed_no; // as the metadata panel: included by default
    auto reply = c.reply;
    with_target(c, [reply, makernotes, edits](CommandTarget &t) {
        json::Value r;
        Glib::ustring err;
        if (!t.getMetadata(makernotes, edits, r, err)) {
            throw std::runtime_error(err.empty() ? "cannot read the metadata"
                                                 : err.raw());
        }
        reply->ok(r);
    });
}


// the special names of `apply`: they cannot be mistaken for a file name
// (a file called like this can be given as "./:neutral")
const char *const PROFILE_NEUTRAL = ":neutral";
const char *const PROFILE_DEFAULT = ":default";


void cmd_apply(Context &c, Args &a)
{
    const char *usage =
        "usage: apply [--append] [--merge KEY] PROFILE | apply :neutral | "
        "apply :default";
    const bool append = take_flag(a, "--append");
    Glib::ustring merge_key;
    const bool merge = take_option(a, "--merge", merge_key);
    if (a.size() != 1 || (merge && merge_key.empty())) {
        throw std::runtime_error(usage);
    }
    auto reply = c.reply;

    if (merge && (a[0] == PROFILE_NEUTRAL || a[0] == PROFILE_DEFAULT)) {
        throw std::runtime_error("--merge cannot be used with " + a[0]);
    }
    if (a[0] == PROFILE_NEUTRAL || a[0] == PROFILE_DEFAULT) {
        // the neutral profile, or the default one of the preferences (which
        // can be a dynamic profile, depending on the image): replaces all the
        // parameters, as choosing it in the profile panel does
        if (append) {
            throw std::runtime_error("--append cannot be used with " + a[0]);
        }
        if (!c.host.current()) {
            no_image();
        }
        const bool neutral = (a[0] == PROFILE_NEUTRAL);
        c.host.whenReady(reply, [neutral, reply](CommandTarget &t) {
            std::unique_ptr<pp::PartialProfile> prof;
            if (neutral) {
                auto store = ProfileStore::getInstance();
                pp::ProcParams params;
                store->getProfile(store->getInternalDefaultPSE())
                    ->applyTo(params);
                prof.reset(new pp::FullPartialProfile(params));
            } else {
                prof = t.getDefaultProfile();
            }
            if (!prof) {
                throw std::runtime_error("cannot load the default profile");
            }
            if (!t.applyProfile(*prof, neutral ? "Neutral" : "Default")) {
                throw std::runtime_error("cannot apply the profile");
            }
            reply->ok();
        });
        return;
    }

    auto prof = abspath(a[0], c.cwd);
    if (!Glib::file_test(prof, Glib::FILE_TEST_IS_REGULAR)) {
        throw std::runtime_error("no such profile: " + prof);
    }
    if (!c.host.current()) {
        no_image();
    }
    pp::FilePartialProfile fp(nullptr, prof, append);
    {
        pp::ProcParams tmp;
        if (!fp.applyTo(tmp)) {
            throw std::runtime_error("cannot load the profile: " + prof);
        }
    }
    auto label = Glib::path_get_basename(prof);
    if (append) {
        label += "+";
    }
    const std::string key = merge_key.raw();
    c.host.whenReady(reply, [fp, label, key, reply](CommandTarget &t) {
        if (!(key.empty() ? t.applyProfile(fp, label)
                          : t.applyProfileMerged(fp, label, key))) {
            throw std::runtime_error("cannot apply the profile");
        }
        reply->ok();
    });
}


// the completion of a command that writes an image: {"file", "width", "height"}
ImageDone image_reply(const ReplyPtr &reply, const std::string &format = "")
{
    return [reply, format](bool ok, const Glib::ustring &msg, int w, int h) {
        if (!ok) {
            reply->fail(msg);
            return;
        }
        json::Value r = json::Value::object();
        r.set("file", msg);
        if (w >= 0 && h >= 0) {
            r.set("width", w).set("height", h);
        }
        if (!format.empty()) {
            r.set("format", format);
        }
        if (w < 0 || h < 0) {
            r.set("queued", true);
        }
        reply->ok(r);
    };
}


void cmd_preview(Context &c, Args &a)
{
    Glib::ustring sv, cv;
    double scale = 1.0;
    int cx = 0, cy = 0, cw = 0, ch = 0;
    if (take_option(a, "--scale", sv) && (!parse_double(sv, scale) || scale <= 0)) {
        throw std::runtime_error("invalid --scale: " + sv);
    }
    if (take_option(a, "--crop", cv)) {
        std::vector<Glib::ustring> parts = Glib::Regex::split_simple(",", cv);
        if (parts.size() != 4 || !parse_int(parts[0], cx) ||
            !parse_int(parts[1], cy) || !parse_int(parts[2], cw) ||
            !parse_int(parts[3], ch) || cw <= 0 || ch <= 0) {
            throw std::runtime_error("invalid --crop (expected X,Y,W,H): " + cv);
        }
    }
    if (a.size() != 1) {
        throw std::runtime_error("usage: preview OUTFILE [--scale F] [--crop X,Y,W,H]");
    }
    auto out = abspath(a[0], c.cwd);
    if (!c.host.current()) {
        no_image();
    }
    auto reply = c.reply;
    c.host.whenReady(reply, [=](CommandTarget &t) {
        t.renderPreview(out, scale, cx, cy, cw, ch, image_reply(reply));
    });
}


// thumbnail INFILE OUTFILE SIZE [--no-profile]: needs no image
void cmd_thumbnail(Context &c, Args &a)
{
    const bool no_profile = take_flag(a, "--no-profile");
    int size = 0;
    if (a.size() != 3 || !parse_int(a[2], size) || size < 1 || size > 32768) {
        throw std::runtime_error(
            "usage: thumbnail INFILE OUTFILE SIZE [--no-profile]");
    }
    const auto in = abspath(a[0], c.cwd);
    const auto out = abspath(a[1], c.cwd);
    const auto sidecar = no_profile ? Glib::ustring() : c.host.paramFileFor(in);
    ThumbnailFileResult res;
    Glib::ustring err;
    if (!makeThumbnailFile(in, out, size, sidecar, res, err)) {
        throw std::runtime_error(err);
    }
    json::Value r = json::Value::object();
    r.set("file", out)
        .set("width", res.width)
        .set("height", res.height)
        .set("source", res.source)
        .set("profile", res.profile);
    c.reply->ok(r);
}


// the formats that `export` can write: the three built in ones and the extra
// ones of the image I/O manager
std::vector<std::string> export_formats()
{
    std::vector<std::string> ret = {"jpg", "tif", "png"};
    for (auto &p : ImageIOManager::getInstance()->getSaveFormats()) {
        if (std::find(ret.begin(), ret.end(), p.first) == ret.end()) {
            ret.push_back(p.first);
        }
    }
    return ret;
}


void cmd_export(Context &c, Args &a)
{
    const char *usage =
        "usage: export OUTFILE [--format F] [--quality N] [--subsampling N] "
        "[--bits N] [--float] [--compression none|zip] [--overwrite] [--fast [SIZE]] [--profile FILE]"
        " | export --list-formats";
    const auto formats = export_formats();

    if (take_flag(a, "--list-formats")) {
        if (!a.empty()) {
            throw std::runtime_error(usage);
        }
        json::Value r = json::Value::array();
        for (auto &f : formats) {
            r.push(f);
        }
        c.reply->ok(r);
        return;
    }

    ExportRequest req;
    Glib::ustring fv, qv, sv, bv, cv;
    const bool has_format = take_option(a, "--format", fv);
    const bool has_quality = take_option(a, "--quality", qv);
    const bool has_subs = take_option(a, "--subsampling", sv);
    const bool has_bits = take_option(a, "--bits", bv);
    const bool has_comp = take_option(a, "--compression", cv);
    const bool has_float = take_flag(a, "--float");
    Glib::ustring pv;
    if (take_option(a, "--profile", pv)) {
        // a partial profile (sidecar) that overrides settings for this export
        // only: it is not applied to the image, so the history is untouched
        req.profile = abspath(pv, c.cwd);
        if (!Glib::file_test(req.profile, Glib::FILE_TEST_IS_REGULAR)) {
            throw std::runtime_error("no such profile: " + req.profile);
        }
        pp::ProcParams tmp;
        if (!pp::FilePartialProfile(nullptr, req.profile, false).applyTo(tmp)) {
            throw std::runtime_error("cannot load the profile: " + req.profile);
        }
    }
    req.overwrite = take_flag(a, "--overwrite");
    // `--fast` takes an optional SIZE (the long edge, in pixels): it is the
    // number that follows it, if the output file is still there without it
    for (auto it = a.begin(); it != a.end(); ++it) {
        if (*it != "--fast") {
            continue;
        }
        req.fast = true;
        auto n = std::next(it);
        int sz = 0;
        const bool other = a.size() >= 3; // OUTFILE besides `--fast N`
        if (n != a.end() && other && parse_int(*n, sz) && (*n)[0] != '-') {
            if (sz < 1 || sz > 100000) {
                throw std::runtime_error(
                    "invalid --fast size (expected 1-100000): " + *n);
            }
            req.fastSize = sz;
            a.erase(it, n + 1);
        } else {
            a.erase(it);
        }
        break;
    }
    for (auto &x : a) {
        if (x.compare(0, 2, "--") == 0) {
            throw std::runtime_error("unknown option: " + x);
        }
    }
    if (a.size() != 1) {
        throw std::runtime_error(usage);
    }
    req.outfile = abspath(a[0], c.cwd);

    // the format: explicit, or from the extension
    std::string fmt;
    if (has_format) {
        fmt = fv.lowercase();
    } else {
        const auto dot = a[0].rfind('.');
        if (dot == Glib::ustring::npos || dot + 1 >= a[0].size()) {
            throw std::runtime_error(
                "cannot tell the format of " + a[0] + ": use --format");
        }
        fmt = a[0].substr(dot + 1).lowercase();
    }
    if (fmt == "jpeg") {
        fmt = "jpg";
    } else if (fmt == "tiff") {
        fmt = "tif";
    }
    if (std::find(formats.begin(), formats.end(), fmt) == formats.end()) {
        std::string l;
        for (auto &f : formats) {
            l += (l.empty() ? "" : ", ") + f;
        }
        throw std::runtime_error("unknown format \"" + fmt +
                                 "\" (available: " + l + ")");
    }
    req.format = fmt;

    auto reject = [&](bool given, const char *opt, const char *only) {
        if (given) {
            throw std::runtime_error(std::string(opt) + " is only valid for " +
                                     only);
        }
    };
    auto num = [](const Glib::ustring &v, const char *opt, int lo, int hi) {
        int n;
        if (!parse_int(v, n) || n < lo || n > hi) {
            throw std::runtime_error(Glib::ustring::compose(
                "invalid %1 (expected %2-%3): %4", opt, lo, hi, v));
        }
        return n;
    };

    if (fmt == "jpg") {
        reject(has_bits, "--bits", "tif and png");
        reject(has_float, "--float", "tif");
        reject(has_comp, "--compression", "tif");
        req.bits = 8;
        if (has_quality) {
            req.quality = num(qv, "--quality", 0, 100);
        }
        if (has_subs) {
            req.subsampling = num(sv, "--subsampling", 1, 3);
        }
    } else if (fmt == "png") {
        reject(has_quality, "--quality", "jpg");
        reject(has_subs, "--subsampling", "jpg");
        reject(has_float, "--float", "tif");
        reject(has_comp, "--compression", "tif");
        req.bits = 8;
        if (has_bits) {
            req.bits = num(bv, "--bits", 8, 16);
            if (req.bits != 8 && req.bits != 16) {
                throw std::runtime_error("--bits must be 8 or 16 for png");
            }
        }
    } else if (fmt == "tif") {
        reject(has_quality, "--quality", "jpg");
        reject(has_subs, "--subsampling", "jpg");
        req.bits = 16;
        if (has_bits) {
            req.bits = num(bv, "--bits", 8, 32);
            if (req.bits != 8 && req.bits != 16 && req.bits != 32) {
                throw std::runtime_error("--bits must be 8, 16 or 32 for tif");
            }
        }
        // 32 bits are always floating point, as for ART-cli -b32
        req.isFloat = has_float || req.bits == 32;
        if (req.isFloat && req.bits == 8) {
            throw std::runtime_error("--float needs --bits 16 or 32");
        }
        if (has_comp) {
            if (cv != "none" && cv != "zip") {
                throw std::runtime_error(
                    "invalid --compression (expected none or zip): " + cv);
            }
            req.uncompressed = (cv == "none");
        }
    } else {
        // extra formats: no options
        reject(has_quality, "--quality", "jpg");
        reject(has_subs, "--subsampling", "jpg");
        reject(has_bits, "--bits", "tif and png");
        reject(has_float, "--float", "tif");
        reject(has_comp, "--compression", "tif");
        req.bits = 32;
    }

    if (!c.host.current()) {
        no_image();
    }
    auto reply = c.reply;
    c.host.whenReady(reply, [=](CommandTarget &t) {
        t.exportImage(req, image_reply(reply, req.format));
    });
}


void cmd_get_spot_wb(Context &c, Args &a)
{
    // X Y W H, or X,Y,W,H as for preview --crop
    const char *usage = "usage: get-spot-wb X Y W H";
    if (a.size() == 1) {
        a = Glib::Regex::split_simple(",", a[0]);
    }
    int v[4];
    if (a.size() != 4) {
        throw std::runtime_error(usage);
    }
    for (int i = 0; i < 4; ++i) {
        if (!parse_int(a[i], v[i])) {
            throw std::runtime_error(usage);
        }
    }
    const int x = v[0], y = v[1], w = v[2], h = v[3];
    if (w <= 0 || h <= 0) {
        throw std::runtime_error("the rectangle must not be empty");
    }
    // the work (and the memory) is proportional to the area
    constexpr long long MAX_AREA = 1000000;
    if (static_cast<long long>(w) * h > MAX_AREA) {
        throw std::runtime_error("the rectangle is too large (at most 1000000 pixels)");
    }
    if (!c.host.current()) {
        no_image();
    }
    auto reply = c.reply;
    c.host.whenReady(reply, [=](CommandTarget &t) {
        int fw = 0, fh = 0;
        if (!t.getFullSize(fw, fh)) {
            throw std::runtime_error("cannot read the image size");
        }
        if (x < 0 || y < 0 || x + w > fw || y + h > fh) {
            throw std::runtime_error(Glib::ustring::compose(
                "rectangle out of bounds (full image is %1x%2)", fw, fh));
        }
        SpotWB wb;
        if (!t.getSpotWB(x, y, w, h, wb)) {
            throw std::runtime_error("cannot compute the white balance");
        }
        // the engine's multipliers have an arbitrary overall scale (it differs
        // between a measured and a computed white balance): report them
        // relative to the green channel
        if (wb.green > 0) {
            wb.red /= wb.green;
            wb.blue /= wb.green;
            wb.green = 1;
        }
        json::Value r = json::Value::object();
        r.set("temperature", wb.temperature)
            .set("tint", wb.tint)
            .set("red_multiplier", wb.red)
            .set("green_multiplier", wb.green)
            .set("blue_multiplier", wb.blue);
        reply->ok(r);
    });
}


// the parameters of a LUT (a CTL script, or an OCIO/JSON LUT): what a client
// needs to build the controls that Film Simulation shows for it
const char *clut_param_type(CLUTParamType t)
{
    switch (t) {
    case CLUTParamType::PT_INT:
        return "int";
    case CLUTParamType::PT_FLOAT:
        return "float";
    case CLUTParamType::PT_BOOL:
        return "bool";
    case CLUTParamType::PT_CHOICE:
        return "choice";
    case CLUTParamType::PT_CURVE:
        return "curve";
    case CLUTParamType::PT_FLATCURVE:
        return "flatcurve";
    case CLUTParamType::PT_FLATCURVE_PERIODIC:
        return "flatcurve_periodic";
    case CLUTParamType::PT_HUESAT:
        return "huesat";
    }
    return "float";
}


// A label of a script can be `$KEY;default text` or `$KEY`: a key of the GUI's
// translations (the same rule as the labels of the GUI), in the language of the
// preferences. Anything else is used as it is.
Glib::ustring clut_label(const Glib::ustring &l)
{
    if (l.empty() || l[0] != '$') {
        return l;
    }
    const auto pos = l.find(';');
    if (pos == Glib::ustring::npos) {
        return utils::M(l.substr(1));
    }
    const auto key = l.substr(1, pos - 1);
    const auto res = utils::M(key);
    return res == key ? l.substr(pos + 1) : res;
}


json::Value clut_values(const std::vector<double> &v)
{
    json::Value r = json::Value::array();
    for (auto d : v) {
        r.push(d);
    }
    return r;
}


void cmd_get_clut_params(Context &c, Args &a)
{
    if (a.size() != 1) {
        throw std::runtime_error("usage: get-clut-params FILE");
    }
    const auto file = abspath(a[0], c.cwd);
    if (!Glib::file_test(file, Glib::FILE_TEST_IS_REGULAR)) {
        throw std::runtime_error("no such file: " + file);
    }
    auto list = CLUTApplication::get_param_descriptors(file);
    json::Value params = json::Value::array();
    for (auto &d : list) {
        json::Value p = json::Value::object();
        p.set("name", d.name)
            .set("type", clut_param_type(d.type))
            .set("label", clut_label(d.gui_name))
            .set("group", clut_label(d.gui_group))
            .set("tooltip", clut_label(d.gui_tooltip))
            .set("min", d.value_min)
            .set("max", d.value_max)
            .set("step", d.gui_step)
            .set("default", clut_values(d.value_default));
        if (d.type == CLUTParamType::PT_CHOICE) {
            json::Value ch = json::Value::array();
            for (auto &o : d.choices) {
                json::Value e = json::Value::object();
                e.set("label", clut_label(o.first)).set("value", o.second);
                ch.push(e);
            }
            p.set("choices", ch);
        }
        params.push(p);
    }
    json::Value presets = json::Value::array();
    for (auto &pr : list.get_presets()) {
        CLUTParamValueMap values;
        if (!list.apply_preset(pr.first, values)) {
            continue;
        }
        json::Value vals = json::Value::object();
        for (auto &v : values) {
            vals.set(v.first, clut_values(v.second));
        }
        json::Value e = json::Value::object();
        e.set("key", pr.first).set("label", clut_label(pr.second)).set("values", vals);
        presets.push(e);
    }
    json::Value r = json::Value::object();
    r.set("params", params).set("presets", presets);
    c.reply->ok(r);
}


// ---- history and snapshots -------------------------------------------------

bool parse_count(Args &a, int &n)
{
    n = 1;
    if (a.size() > 1 || (a.size() == 1 && (!parse_int(a[0], n) || n < 1))) {
        return false;
    }
    return true;
}


// the state of the history after a move: the selected entry (-1 if none, as
// when a snapshot is active), the number of entries, the text of the selected
// entry (null if none) and the active snapshot (null if none)
json::Value history_state(CommandTarget &t)
{
    auto v = t.getHistoryEntries();
    const int i = t.getHistoryIndex();
    const int s = t.getSnapshotIndex();
    auto names = t.getSnapshotNames();
    json::Value r = json::Value::object();
    r.set("selected", i)
        .set("count", v.size())
        .set("text", i >= 0 && i < int(v.size()) ? json::Value(v[i].text)
                                                 : json::Value())
        .set("snapshot", s >= 0 && s < int(names.size()) ? json::Value(names[s])
                                                         : json::Value());
    return r;
}


void cmd_get_history(Context &c, Args &a)
{
    auto reply = c.reply;
    with_target(c, [reply](CommandTarget &t) {
        auto v = t.getHistoryEntries();
        int sel = t.getHistoryIndex();
        json::Value entries = json::Value::array();
        for (size_t i = 0; i < v.size(); ++i) {
            json::Value e = json::Value::object();
            e.set("index", i)
                .set("selected", int(i) == sel)
                .set("text", v[i].text)
                .set("value", v[i].value);
            entries.push(e);
        }
        json::Value r = json::Value::object();
        r.set("selected", sel).set("entries", entries);
        reply->ok(r);
    });
}


void undo_redo(Context &c, Args &a, int dir)
{
    int n;
    if (!parse_count(a, n)) {
        throw std::runtime_error(dir < 0 ? "usage: undo [N]" : "usage: redo [N]");
    }
    auto reply = c.reply;
    with_target(c, [reply, n, dir](CommandTarget &t) {
        int size = t.getHistoryEntries().size();
        int idx = t.getHistoryIndex();
        if (idx < 0) {
            if (dir > 0) {
                throw std::runtime_error(
                    "no history entry is selected (a snapshot is active): use "
                    "history-goto");
            }
            idx = size - 1; // as the Undo button: from the latest entry
        }
        int target = idx + dir * n;
        if (target < 0 || target >= size) {
            throw std::runtime_error(dir < 0 ? "nothing to undo"
                                             : "nothing to redo");
        }
        t.selectHistoryIndex(target);
        reply->ok(history_state(t));
    });
}


void cmd_history_goto(Context &c, Args &a)
{
    int n;
    if (a.size() != 1 || !parse_int(a[0], n)) {
        throw std::runtime_error("usage: history-goto INDEX");
    }
    auto reply = c.reply;
    with_target(c, [reply, n](CommandTarget &t) {
        if (!t.selectHistoryIndex(n)) {
            throw std::runtime_error(Glib::ustring::compose(
                "no such history entry (valid: 0..%1)",
                int(t.getHistoryEntries().size()) - 1));
        }
        reply->ok(history_state(t));
    });
}


void cmd_get_snapshots(Context &c, Args &a)
{
    auto reply = c.reply;
    with_target(c, [reply](CommandTarget &t) {
        auto names = t.getSnapshotNames();
        int sel = t.getSnapshotIndex();
        json::Value r = json::Value::array();
        for (size_t i = 0; i < names.size(); ++i) {
            json::Value e = json::Value::object();
            e.set("name", names[i]).set("active", int(i) == sel);
            r.push(e);
        }
        reply->ok(r);
    });
}


void cmd_snapshot_activate(Context &c, Args &a)
{
    if (a.size() != 1) {
        throw std::runtime_error("usage: snapshot-activate NAME");
    }
    auto name = a[0];
    auto reply = c.reply;
    with_target(c, [reply, name](CommandTarget &t) {
        if (!t.activateSnapshot(name)) {
            throw std::runtime_error("no snapshot named \"" + name + "\"");
        }
        reply->ok();
    });
}


void cmd_snapshot_add(Context &c, Args &a)
{
    if (a.size() > 1) {
        throw std::runtime_error("usage: snapshot-add [NAME]");
    }
    Glib::ustring name = a.empty() ? Glib::ustring() : a[0];
    auto reply = c.reply;
    with_target(c, [reply, name](CommandTarget &t) {
        auto nm = name;
        if (nm.empty()) {
            auto names = t.getSnapshotNames();
            for (int i = 1;; ++i) {
                nm = Glib::ustring::compose("Snapshot %1", i);
                if (std::find(names.begin(), names.end(), nm) == names.end()) {
                    break;
                }
            }
        }
        pp::ProcParams params;
        if (!t.getCurrentParams(params)) {
            throw std::runtime_error("cannot read the current parameters");
        }
        Glib::ustring err;
        if (!t.addSnapshot(nm, params, err)) {
            throw std::runtime_error(err);
        }
        json::Value r = json::Value::object();
        r.set("name", nm);
        reply->ok(r);
    });
}


void cmd_snapshot_remove(Context &c, Args &a)
{
    if (a.size() != 1) {
        throw std::runtime_error("usage: snapshot-remove NAME");
    }
    auto name = a[0];
    auto reply = c.reply;
    with_target(c, [reply, name](CommandTarget &t) {
        Glib::ustring err;
        if (!t.removeSnapshot(name, err)) {
            throw std::runtime_error(err);
        }
        reply->ok();
    });
}


void cmd_snapshot_overwrite(Context &c, Args &a)
{
    if (a.size() != 1) {
        throw std::runtime_error("usage: snapshot-overwrite NAME");
    }
    auto name = a[0];
    auto reply = c.reply;
    with_target(c, [reply, name](CommandTarget &t) {
        pp::ProcParams params;
        if (!t.getCurrentParams(params)) {
            throw std::runtime_error("cannot read the current parameters");
        }
        Glib::ustring err;
        if (!t.overwriteSnapshot(name, params, err)) {
            throw std::runtime_error(err);
        }
        reply->ok();
    });
}


void cmd_get_version(Context &c, Args &a)
{
    if (a.size() != 0) {
        throw std::runtime_error("usage: get-version");
    }

    json::Value r = json::Value::object();

    std::string about_file_name =
        Glib::build_filename(gui::Options::ART_base_dir, "AboutThisBuild.txt");

    r.set("version", std::string(ART_VERSION));
    
    if (Glib::file_test(about_file_name, Glib::FILE_TEST_EXISTS)) {
        FILE *f = g_fopen(about_file_name.c_str(), "rt");

        if (f != nullptr) {
            char buffer[1024];
            std::ostringstream ostr;

            while (fgets(buffer, 1024, f)) {
                ostr << buffer;
            }

            fclose(f);

            r.set("about", ostr.str());
        }
    }
    
    c.reply->ok(r);
}       


void cmd_get_config(Context &c, Args &a)
{
    if (a.size() != 0) {
        throw std::runtime_error("usage: get-config");
    }

    // absolute and normalised (no "..", "." or repeated slashes), against the
    // working directory of this process: they are its directories, not the
    // client's. A directory that is not set stays empty
    const auto dir = [](const Glib::ustring &d) {
        return d.empty() ? std::string() : abspath(d, "").raw();
    };

    json::Value r = json::Value::object();
    r.set("mode", c.host.mode());
    r.set("data-dir", dir(gui::Options::ART_base_dir));
    r.set("user-config-dir", dir(gui::Options::user_config_dir));
    r.set("cache-dir", dir(gui::Options::cacheBaseDir));
    c.reply->ok(r);
}

} // namespace


void registerActiveImageVerbs(Dispatcher &d)
{
    d.add("apply", cmd_apply);
    d.add("get-params", cmd_get_params);
    d.add("get-info", cmd_get_info);
    d.add("get-metadata", cmd_get_metadata);
    d.add("get-history", cmd_get_history);
    d.add("undo", [](Context &c, Args &a) { undo_redo(c, a, -1); });
    d.add("redo", [](Context &c, Args &a) { undo_redo(c, a, +1); });
    d.add("history-goto", cmd_history_goto);
    d.add("get-snapshots", cmd_get_snapshots);
    d.add("snapshot-activate", cmd_snapshot_activate);
    d.add("snapshot-add", cmd_snapshot_add);
    d.add("snapshot-remove", cmd_snapshot_remove);
    d.add("snapshot-overwrite", cmd_snapshot_overwrite);
    d.add("preview", cmd_preview);
    d.add("thumbnail", cmd_thumbnail);
    d.add("get-spot-wb", cmd_get_spot_wb);
    d.add("get-clut-params", cmd_get_clut_params);
    d.add("export", cmd_export);
    d.add("get-version", cmd_get_version);
    d.add("get-config", cmd_get_config);
}

}}} // namespace art::engine::remote
