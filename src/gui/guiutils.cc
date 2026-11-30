/* -*- C++ -*-
 *
 *  This file is part of ART.
 *
 *  Copyright (c) 2004-2025 the RawTherapee developers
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
#include "guiutils.h"
#include "../engine/iccstore.h"
#include "../engine/rt_math.h"
#include "../engine/utils.h"
#include "../utils/multilangmgr.h"
#include "options.h"
#include "rtimage.h"
#include <cairomm/cairomm.h>

#include <algorithm>
#include <assert.h>
#include <iomanip>
#include <iostream>

#ifdef WIN32
#include <windows.h>
#endif

namespace art { namespace gui {
using namespace utils;


std::shared_ptr<RTSurface> MyExpander::inconsistentImage;
std::shared_ptr<RTSurface> MyExpander::enabledImage;
std::shared_ptr<RTSurface> MyExpander::disabledImage;
std::shared_ptr<RTSurface> MyExpander::openedImage;
std::shared_ptr<RTSurface> MyExpander::closedImage;

namespace {

constexpr double MyExpander_disabled_opacity = 0.35;

} // namespace

IdleRegister::~IdleRegister() { destroy(); }

void IdleRegister::add(std::function<bool()> function, gint priority)
{
    const auto dispatch = [](gpointer data) -> gboolean {
        DataWrapper *const data_wrapper = static_cast<DataWrapper *>(data);

        if (!data_wrapper->function()) {
            data_wrapper->self->mutex.lock();
            data_wrapper->self->ids.erase(data_wrapper);
            data_wrapper->self->mutex.unlock();

            delete data_wrapper;
            return FALSE;
        }

        return TRUE;
    };

    DataWrapper *const data_wrapper =
        new DataWrapper{this, std::move(function)};

    mutex.lock();
    ids[data_wrapper] =
        gdk_threads_add_idle_full(priority, dispatch, data_wrapper, nullptr);
    mutex.unlock();
}

void IdleRegister::destroy()
{
    mutex.lock();
    for (const auto &id : ids) {
        g_source_remove(id.second);
        delete id.first;
    }
    ids.clear();
    mutex.unlock();
}

Glib::ustring escapeHtmlChars(const Glib::ustring &src)
{

    // Sources chars to be escaped
    static const Glib::ustring srcChar("&<>");

    // Destination strings, in the same order than the source
    static std::vector<Glib::ustring> dstChar(3);
    dstChar.at(0) = "&amp;";
    dstChar.at(1) = "&lt;";
    dstChar.at(2) = "&gt;";

    // Copying the original string, that will be modified
    Glib::ustring dst(src);

    // Iterating all chars of the copy of the source string
    for (size_t i = 0; i < dst.length();) {

        // Looking out if it's part of the characters to be escaped
        size_t pos = srcChar.find_first_of(dst.at(i), 0);

        if (pos != Glib::ustring::npos) {
            // If yes, replacing the char in the destination string
            dst.replace(i, 1, dstChar.at(pos));
            // ... and going forward  by the length of the new string
            i += dstChar.at(pos).length();
        } else {
            ++i;
        }
    }

    return dst;
}

void setExpandAlignProperties(Gtk::Widget *widget, bool hExpand, bool vExpand,
                              enum Gtk::Align hAlign, enum Gtk::Align vAlign)
{
    widget->set_hexpand(hExpand);
    widget->set_vexpand(vExpand);
    widget->set_halign(hAlign);
    widget->set_valign(vAlign);
}

Glib::ustring formatPipelineTimes(const art::engine::PipelineTimes &t)
{
    auto fmt = [](double ms) -> Glib::ustring {
        return ms < 1000.0 ? Glib::ustring::format(std::fixed,
                                                   std::setprecision(0), ms) +
                                 " ms"
                           : Glib::ustring::format(std::fixed,
                                                   std::setprecision(2),
                                                   ms / 1000.0) +
                                 " s";
    };
    if (t.gpu_used()) {
        return Glib::ustring::compose("%1 (CPU %2, GPU %3)", fmt(t.wall_ms),
                                      fmt(t.cpu_ms()), fmt(t.gpu_ms));
    }
    return Glib::ustring::compose("%1", fmt(t.wall_ms));
}

Gtk::Border getPadding(const Glib::RefPtr<Gtk::StyleContext> style)
{
    Gtk::Border padding;
    if (!style) {
        return padding;
    }

    int s = (double)1;
    padding = style->get_padding();
    if (s > 1) {
        padding.set_left(padding.get_left() * s);
        padding.set_right(padding.get_right() * s);
        padding.set_top(padding.get_top() * s);
        padding.set_bottom(padding.get_bottom() * s);
    }

    return padding;
}

bool removeIfThere(Gtk::Container *cont, Gtk::Widget *w, bool increference)
{

    Glib::ListHandle<Gtk::Widget *> list = cont->get_children();
    Glib::ListHandle<Gtk::Widget *>::iterator i = list.begin();

    for (; i != list.end() && *i != w; ++i)
        ;

    if (i != list.end()) {
        if (increference) {
            w->reference();
        }

        cont->remove(*w);
        return true;
    } else {
        return false;
    }
}

void thumbInterp(const unsigned char *src, int sw, int sh, unsigned char *dst,
                 int dw, int dh)
{

    if (options.thumbInterp == 0) {
        art::engine::nearestInterp(src, sw, sh, dst, dw, dh);
    } else if (options.thumbInterp == 1) {
        art::engine::bilinearInterp(src, sw, sh, dst, dw, dh);
    }
}

bool confirmOverwrite(Gtk::Window &parent, const std::string &filename)
{
    bool safe = true;

    if (Glib::file_test(filename, Glib::FILE_TEST_EXISTS)) {
        Glib::ustring msg_ = Glib::ustring("<b>\"") +
                             Glib::path_get_basename(filename) +
                             "\": " + M("MAIN_MSG_ALREADYEXISTS") + "</b>\n" +
                             M("MAIN_MSG_QOVERWRITE");
        Gtk::MessageDialog msgd(parent, msg_, true, Gtk::MESSAGE_WARNING,
                                Gtk::BUTTONS_YES_NO, true);
        safe = (msgd.run() == Gtk::RESPONSE_YES);
    }

    return safe;
}

void writeFailed(Gtk::Window &parent, const std::string &filename)
{
    Glib::ustring msg_ =
        Glib::ustring::compose(M("MAIN_MSG_WRITEFAILED"), filename);
    Gtk::MessageDialog msgd(parent, msg_, true, Gtk::MESSAGE_ERROR,
                            Gtk::BUTTONS_OK, true);
    msgd.run();
}

void drawCrop(Glib::RefPtr<Gtk::StyleContext> style,
              Cairo::RefPtr<Cairo::Context> cr, int imx, int imy, int imw,
              int imh, int startx, int starty, double scale,
              const art::engine::procparams::CropParams &cparams, bool drawGuide,
              bool useBgColor, bool fullImageVisible)
{

    cr->set_line_width(0.);
    cr->rectangle(imx, imy, imw, imh);
    cr->clip();

    double c1x = (cparams.x - startx) * scale;
    double c1y = (cparams.y - starty) * scale;
    double c2x = (cparams.x + cparams.w - startx) * scale -
                 (fullImageVisible ? 0.0 : 1.0);
    double c2y = (cparams.y + cparams.h - starty) * scale -
                 (fullImageVisible ? 0.0 : 1.0);

    // crop overlay color, linked with crop windows background
    if ((!style && options.bgcolor == 0) || !useBgColor) {
        cr->set_source_rgba(
            options.cutOverlayBrush[0], options.cutOverlayBrush[1],
            options.cutOverlayBrush[2], options.cutOverlayBrush[3]);
    } else if (options.bgcolor == 1) {
        cr->set_source_rgb(0, 0, 0);
    } else if (options.bgcolor == 2) {
        cr->set_source_rgb(1, 1, 1);
    } else if (options.bgcolor == 3) {
        cr->set_source_rgb(0.467, 0.467, 0.467);
    }

    if (style && options.bgcolor == 0 && useBgColor) {
        style->render_background(cr, imx, imy, imw + 0.5, round(c1y) + 0.5);
        style->render_background(cr, imx, round(imy + c2y) + 0.5, imw + 0.5,
                                 round(imh - c2y) + 0.5);
        style->render_background(cr, imx, imy + c1y - 1, round(c1x) + 0.5,
                                 round(c2y - c1y + 2) + 0.5);
        style->render_background(cr, round(imx + c2x) + 0.5, imy + c1y - 1,
                                 round(imw - c2x) + 0.5,
                                 round(c2y - c1y + 2) + 0.5);
    } else {
        cr->rectangle(imx, imy, imw + 0.5, round(c1y) + 0.5);
        cr->rectangle(imx, round(imy + c2y) + 0.5, imw + 0.5,
                      round(imh - c2y) + 0.5);
        cr->rectangle(imx, round(imy + c1y) + 0.5, round(c1x) + 0.5,
                      round(c2y - c1y + 1) + 0.5);
        cr->rectangle(round(imx + c2x) + 0.5, round(imy + c1y) + 0.5,
                      round(imw - c2x) + 0.5, round(c2y - c1y + 1) + 0.5);
        cr->fill();
    }

    // rectangle around the cropped area and guides
    if (cparams.guide != "None" && drawGuide) {
        double rectx1 = round(c1x) + imx + 0.5;
        double recty1 = round(c1y) + imy + 0.5;
        double rectx2 = round(c2x) + imx + 0.5;
        double recty2 = round(c2y) + imy + 0.5;

        if (fullImageVisible) {
            rectx2 = std::min(rectx2, imx + imw - 0.5);
            recty2 = std::min(recty2, imy + imh - 0.5);
        }

        cr->set_line_width(1.0);
        cr->set_source_rgba(1.0, 1.0, 1.0, 0.618);
        cr->move_to(rectx1, recty1);
        cr->line_to(rectx2, recty1);
        cr->line_to(rectx2, recty2);
        cr->line_to(rectx1, recty2);
        cr->line_to(rectx1, recty1);
        cr->stroke();
        cr->set_source_rgba(0.0, 0.0, 0.0, 0.618);
        std::valarray<double> ds(1);
        ds[0] = 4;
        cr->set_dash(ds, 0);
        cr->move_to(rectx1, recty1);
        cr->line_to(rectx2, recty1);
        cr->line_to(rectx2, recty2);
        cr->line_to(rectx1, recty2);
        cr->line_to(rectx1, recty1);
        cr->stroke();
        ds.resize(0);
        cr->set_dash(ds, 0);

        if (cparams.guide != "Rule of diagonals" &&
            cparams.guide != "Golden Triangle 1" &&
            cparams.guide != "Golden Triangle 2") {
            // draw guide lines
            std::vector<double> horiz_ratios;
            std::vector<double> vert_ratios;

            if (cparams.guide == "Rule of thirds") {
                horiz_ratios.push_back(1.0 / 3.0);
                horiz_ratios.push_back(2.0 / 3.0);
                vert_ratios.push_back(1.0 / 3.0);
                vert_ratios.push_back(2.0 / 3.0);
            } else if (!strncmp(cparams.guide.data(), "Harmonic means", 14)) {
                horiz_ratios.push_back(1.0 - 0.618);
                horiz_ratios.push_back(0.618);
                vert_ratios.push_back(0.618);
                vert_ratios.push_back(1.0 - 0.618);
            } else if (cparams.guide == "Grid" ||
                       cparams.guide == ".GridOverlay") {
                // To have even distribution, normalize it a bit
                const int longSideNumLines =
                    (cparams.guide == "Grid" ? 10 : 20);

                int w = rectx2 - rectx1, h = recty2 - recty1;

                if (w > longSideNumLines && h > longSideNumLines) {
                    if (w > h) {
                        for (int i = 1; i < longSideNumLines; i++) {
                            vert_ratios.push_back((double)i / longSideNumLines);
                        }

                        int shortSideNumLines =
                            (int)round(h * (double)longSideNumLines / w);

                        for (int i = 1; i < shortSideNumLines; i++) {
                            horiz_ratios.push_back((double)i /
                                                   shortSideNumLines);
                        }
                    } else {
                        for (int i = 1; i < longSideNumLines; i++) {
                            horiz_ratios.push_back((double)i /
                                                   longSideNumLines);
                        }

                        int shortSideNumLines =
                            (int)round(w * (double)longSideNumLines / h);

                        for (int i = 1; i < shortSideNumLines; i++) {
                            vert_ratios.push_back((double)i /
                                                  shortSideNumLines);
                        }
                    }
                }
            } else if (cparams.guide == "ePassport") {
                /* Official measurements do not specify exact ratios, just
                 * min/max measurements within which the eyes and chin-crown
                 * distance must lie. I averaged those measurements to produce
                 * these guides. The first horizontal guide is for the crown,
                 * the second is roughly for the nostrils, the third is for the
                 * chin.
                 * http://www.homeoffice.gov.uk/agencies-public-bodies/ips/passports/information-photographers/
                 * "(...) the measurement of the face from the bottom of the
                 * chin to the crown (ie the top of the head, not the top of the
                 * hair) is between 29mm and 34mm."
                 */
                horiz_ratios.push_back(7.0 / 45.0);
                horiz_ratios.push_back(26.0 / 45.0);
                horiz_ratios.push_back(37.0 / 45.0);
                vert_ratios.push_back(0.5);
            }

            // Horizontals
            const double alpha = cparams.guide == ".GridOverlay" ? 0.35 : 0.618;
            for (size_t i = 0; i < horiz_ratios.size(); i++) {
                cr->set_source_rgba(1.0, 1.0, 1.0, alpha);
                cr->move_to(rectx1, recty1 + round((recty2 - recty1) *
                                                   horiz_ratios[i]));
                cr->line_to(rectx2, recty1 + round((recty2 - recty1) *
                                                   horiz_ratios[i]));
                cr->stroke();
                cr->set_source_rgba(0.0, 0.0, 0.0, alpha);
                std::valarray<double> ds(1);
                ds[0] = 4;
                cr->set_dash(ds, 0);
                cr->move_to(rectx1, recty1 + round((recty2 - recty1) *
                                                   horiz_ratios[i]));
                cr->line_to(rectx2, recty1 + round((recty2 - recty1) *
                                                   horiz_ratios[i]));
                cr->stroke();
                ds.resize(0);
                cr->set_dash(ds, 0);
            }

            // Verticals
            for (size_t i = 0; i < vert_ratios.size(); i++) {
                cr->set_source_rgba(1.0, 1.0, 1.0, alpha);
                cr->move_to(rectx1 + round((rectx2 - rectx1) * vert_ratios[i]),
                            recty1);
                cr->line_to(rectx1 + round((rectx2 - rectx1) * vert_ratios[i]),
                            recty2);
                cr->stroke();
                cr->set_source_rgba(0.0, 0.0, 0.0, alpha);
                std::valarray<double> ds(1);
                ds[0] = 4;
                cr->set_dash(ds, 0);
                cr->move_to(rectx1 + round((rectx2 - rectx1) * vert_ratios[i]),
                            recty1);
                cr->line_to(rectx1 + round((rectx2 - rectx1) * vert_ratios[i]),
                            recty2);
                cr->stroke();
                ds.resize(0);
                cr->set_dash(ds, 0);
            }
        } else if (cparams.guide == "Rule of diagonals") {
            double corners_from[4][2];
            double corners_to[4][2];
            int mindim = std::min(rectx2 - rectx1, recty2 - recty1);
            corners_from[0][0] = rectx1;
            corners_from[0][1] = recty1;
            corners_to[0][0] = rectx1 + mindim;
            corners_to[0][1] = recty1 + mindim;
            corners_from[1][0] = rectx1;
            corners_from[1][1] = recty2;
            corners_to[1][0] = rectx1 + mindim;
            corners_to[1][1] = recty2 - mindim;
            corners_from[2][0] = rectx2;
            corners_from[2][1] = recty1;
            corners_to[2][0] = rectx2 - mindim;
            corners_to[2][1] = recty1 + mindim;
            corners_from[3][0] = rectx2;
            corners_from[3][1] = recty2;
            corners_to[3][0] = rectx2 - mindim;
            corners_to[3][1] = recty2 - mindim;

            for (int i = 0; i < 4; i++) {
                cr->set_source_rgba(1.0, 1.0, 1.0, 0.618);
                cr->move_to(corners_from[i][0], corners_from[i][1]);
                cr->line_to(corners_to[i][0], corners_to[i][1]);
                cr->stroke();
                cr->set_source_rgba(0.0, 0.0, 0.0, 0.618);
                std::valarray<double> ds(1);
                ds[0] = 4;
                cr->set_dash(ds, 0);
                cr->move_to(corners_from[i][0], corners_from[i][1]);
                cr->line_to(corners_to[i][0], corners_to[i][1]);
                cr->stroke();
                ds.resize(0);
                cr->set_dash(ds, 0);
            }
        } else if (cparams.guide == "Golden Triangle 1" ||
                   cparams.guide == "Golden Triangle 2") {
            // main diagonal
            if (cparams.guide == "Golden Triangle 2") {
                std::swap(rectx1, rectx2);
            }

            cr->set_source_rgba(1.0, 1.0, 1.0, 0.618);
            cr->move_to(rectx1, recty1);
            cr->line_to(rectx2, recty2);
            cr->stroke();
            cr->set_source_rgba(0.0, 0.0, 0.0, 0.618);
            std::valarray<double> ds(1);
            ds[0] = 4;
            cr->set_dash(ds, 0);
            cr->move_to(rectx1, recty1);
            cr->line_to(rectx2, recty2);
            cr->stroke();
            ds.resize(0);
            cr->set_dash(ds, 0);

            double height = recty2 - recty1;
            double width = rectx2 - rectx1;
            double d = sqrt(height * height + width * width);
            double alpha = asin(width / d);
            double beta = asin(height / d);
            double a = sin(beta) * height;
            double b = sin(alpha) * height;

            double x = (a * b) / height;
            double y = height - (b * (d - a)) / width;
            cr->set_source_rgba(1.0, 1.0, 1.0, 0.618);
            cr->move_to(rectx1, recty2);
            cr->line_to(rectx1 + x, recty1 + y);
            cr->stroke();
            cr->set_source_rgba(0.0, 0.0, 0.0, 0.618);
            ds.resize(1);
            ds[0] = 4;
            cr->set_dash(ds, 0);
            cr->move_to(rectx1, recty2);
            cr->line_to(rectx1 + x, recty1 + y);
            cr->stroke();
            ds.resize(0);
            cr->set_dash(ds, 0);

            x = width - (a * b) / height;
            y = (b * (d - a)) / width;
            cr->set_source_rgba(1.0, 1.0, 1.0, 0.618);
            cr->move_to(rectx2, recty1);
            cr->line_to(rectx1 + x, recty1 + y);
            cr->stroke();
            cr->set_source_rgba(0.0, 0.0, 0.0, 0.618);
            ds.resize(1);
            ds[0] = 4;
            cr->set_dash(ds, 0);
            cr->move_to(rectx2, recty1);
            cr->line_to(rectx1 + x, recty1 + y);
            cr->stroke();
            ds.resize(0);
            cr->set_dash(ds, 0);
        }
    }

    cr->reset_clip();
}

void drawCrop(Cairo::RefPtr<Cairo::Context> cr, int imx, int imy, int imw,
              int imh, int startx, int starty, double scale,
              const art::engine::procparams::CropParams &cparams, bool drawGuide,
              bool useBgColor, bool fullImageVisible)
{
    Glib::RefPtr<Gtk::StyleContext> style(nullptr);
    drawCrop(style, cr, imx, imy, imw, imh, startx, starty, scale, cparams,
             drawGuide, useBgColor, fullImageVisible);
}

/*
bool ExpanderBox::on_draw(const ::Cairo::RefPtr< Cairo::Context> &cr) {

    if (!options.useSystemTheme) {
        Glib::RefPtr<Gdk::Window> window = get_window();
        Glib::RefPtr<Gtk::StyleContext> style = get_style_context ();

        int x_, y_, w_, h_;
        window->get_geometry(x_, y_, w_, h_);
        double x = 0.;
        double y = 0.;
        double w = double(w_);
        double h = double(h_);

        cr->set_antialias (Cairo::ANTIALIAS_NONE);

        // draw a frame
        style->render_background(cr, x, y, w, h);
        / *
        cr->set_line_width (1.0);
        Gdk::RGBA c = style->get_color (Gtk::STATE_FLAG_NORMAL);
        cr->set_source_rgb (c.get_red(), c.get_green(), c.get_blue());
        cr->move_to(x+0.5, y+0.5);
        cr->line_to(x+w, y+0.5);
        cr->line_to(x+w, y+h);
        cr->line_to(x+0.5, y+h);
        cr->line_to(x+0.5, y+0.5);
        cr->stroke ();
        * /
    }
    return Gtk::EventBox::on_draw(cr);
}
*/

ExpanderBox::ExpanderBox(Gtk::Container *p): pC(p)
{
    set_name("ExpanderBox");
// GTK318
#if GTK_MAJOR_VERSION == 3 && GTK_MINOR_VERSION < 20
    set_border_width(2);
#endif
    // GTK318
}

void ExpanderBox::setLevel(int level)
{
    if (level <= 1) {
        set_name("ExpanderBox");
    } else if (level == 2) {
        set_name("ExpanderBox2");
    } else if (level >= 3) {
        set_name("ExpanderBox3");
    }
}

void ExpanderBox::show_all()
{
    // ask childs to show themselves, but not us (remain unchanged)
    Gtk::Container::show_all_children(true);
}

void ExpanderBox::showBox() { Gtk::EventBox::show(); }

void ExpanderBox::hideBox() { Gtk::EventBox::hide(); }

void MyExpander::init()
{
    if (!inconsistentImage) { // if one is null, all are null
        inconsistentImage =
            std::shared_ptr<RTSurface>(new RTSurface("power-inconsistent-small.svg"));
        enabledImage = std::shared_ptr<RTSurface>(new RTSurface("power-on-small.svg"));
        disabledImage =
            std::shared_ptr<RTSurface>(new RTSurface("power-off-small.svg"));
        openedImage =
            std::shared_ptr<RTSurface>(new RTSurface("expander-open-small.svg"));
        closedImage =
            std::shared_ptr<RTSurface>(new RTSurface("expander-closed-small.svg"));
    }
}

void MyExpander::cleanup()
{
    inconsistentImage.reset();
    enabledImage.reset();
    disabledImage.reset();
    openedImage.reset();
    closedImage.reset();
}

MyExpander::MyExpander(bool useEnabled, Gtk::Widget *titleWidget)
    : enabled(false), inconsistent(false), flushEvent(false), expBox(nullptr),
      child(nullptr), headerWidget(nullptr), statusImage(nullptr),
      label(nullptr), useEnabled(useEnabled), overlay_(nullptr),
      overlay_label_(nullptr)
{
    set_spacing(0);
    set_name("MyExpander");
    set_can_focus(false);
    setExpandAlignProperties(this, true, false, Gtk::ALIGN_FILL,
                             Gtk::ALIGN_FILL);

    headerHBox = Gtk::manage(new Gtk::HBox());
    headerHBox->set_can_focus(false);
    setExpandAlignProperties(headerHBox, true, false, Gtk::ALIGN_FILL,
                             Gtk::ALIGN_FILL);

    if (useEnabled) {
        statusImage = Gtk::manage(new RTImage());
        statusImage->set(disabledImage->surface);
        imageEvBox = Gtk::manage(new Gtk::EventBox());
        imageEvBox->add(*statusImage);
        imageEvBox->set_above_child(true);
        imageEvBox->signal_button_release_event().connect(
            sigc::mem_fun(this, &MyExpander::on_enabled_change));
        imageEvBox->signal_enter_notify_event().connect(
            sigc::mem_fun(this, &MyExpander::on_enter_leave_enable), false);
        imageEvBox->signal_leave_notify_event().connect(
            sigc::mem_fun(this, &MyExpander::on_enter_leave_enable), false);
        headerHBox->pack_start(*imageEvBox, Gtk::PACK_SHRINK, 0);
    } else {
        statusImage = Gtk::manage(new RTImage());
        statusImage->set(openedImage->surface);
        headerHBox->pack_start(*statusImage, Gtk::PACK_SHRINK, 0);
    }

    statusImage->set_can_focus(false);

    if (titleWidget) {
        setExpandAlignProperties(titleWidget, true, false, Gtk::ALIGN_FILL,
                                 Gtk::ALIGN_FILL);
        headerHBox->pack_start(*titleWidget, Gtk::PACK_EXPAND_WIDGET, 0);
        headerWidget = titleWidget;
    }

    titleEvBox = Gtk::manage(new Gtk::EventBox());
    titleEvBox->set_name("MyExpanderTitle");
    titleEvBox->set_border_width(2);
    titleEvBox->add(*headerHBox);
    titleEvBox->set_above_child(
        false); // this is the key! By making it below the child, they will get
                // the events first.
    titleEvBox->set_can_focus(false);

    pack_start(*titleEvBox, Gtk::PACK_EXPAND_WIDGET, 0);

    updateStyle();

    titleEvBox->signal_button_release_event().connect(
        sigc::mem_fun(this, &MyExpander::on_toggle));
    titleEvBox->signal_enter_notify_event().connect(
        sigc::mem_fun(this, &MyExpander::on_enter_leave_title), false);
    titleEvBox->signal_leave_notify_event().connect(
        sigc::mem_fun(this, &MyExpander::on_enter_leave_title), false);
}

MyExpander::MyExpander(bool useEnabled, Glib::ustring titleLabel)
    : enabled(false), inconsistent(false), flushEvent(false), expBox(nullptr),
      child(nullptr), headerWidget(nullptr), label(nullptr),
      useEnabled(useEnabled), overlay_(nullptr), overlay_label_(nullptr)
{
    set_spacing(0);
    set_name("MyExpander");
    set_can_focus(false);
    setExpandAlignProperties(this, true, false, Gtk::ALIGN_FILL,
                             Gtk::ALIGN_FILL);

    headerHBox = Gtk::manage(new Gtk::HBox());
    headerHBox->set_can_focus(false);
    setExpandAlignProperties(headerHBox, true, false, Gtk::ALIGN_FILL,
                             Gtk::ALIGN_FILL);

    if (useEnabled) {
        statusImage = Gtk::manage(new RTImage());
        statusImage->set(disabledImage->surface);
        imageEvBox = Gtk::manage(new Gtk::EventBox());
        imageEvBox->set_name("MyExpanderStatus");
        imageEvBox->add(*statusImage);
        imageEvBox->set_above_child(true);
        imageEvBox->signal_button_release_event().connect(
            sigc::mem_fun(this, &MyExpander::on_enabled_change));
        imageEvBox->signal_enter_notify_event().connect(
            sigc::mem_fun(this, &MyExpander::on_enter_leave_enable), false);
        imageEvBox->signal_leave_notify_event().connect(
            sigc::mem_fun(this, &MyExpander::on_enter_leave_enable), false);
        headerHBox->pack_start(*imageEvBox, Gtk::PACK_SHRINK, 0);
    } else {
        statusImage = Gtk::manage(new RTImage());
        statusImage->set(openedImage->surface);
        headerHBox->pack_start(*statusImage, Gtk::PACK_SHRINK, 0);
    }

    statusImage->set_can_focus(false);

    Glib::ustring str("-");

    if (!titleLabel.empty()) {
        str = titleLabel;
    }

    label = Gtk::manage(new Gtk::Label());
    setExpandAlignProperties(label, true, false, Gtk::ALIGN_START,
                             Gtk::ALIGN_CENTER);
    label->set_markup(Glib::ustring("<b>") + escapeHtmlChars(titleLabel) +
                      Glib::ustring("</b>"));
    headerHBox->pack_start(*label, Gtk::PACK_EXPAND_WIDGET, 0);

    titleEvBox = Gtk::manage(new Gtk::EventBox());
    titleEvBox->set_name("MyExpanderTitle");
    titleEvBox->set_border_width(2);
    titleEvBox->add(*headerHBox);
    titleEvBox->set_above_child(
        false); // this is the key! By make it below the child, they will get
                // the events first.
    titleEvBox->set_can_focus(false);

    pack_start(*titleEvBox, Gtk::PACK_EXPAND_WIDGET, 0);

    updateStyle();

    titleEvBox->signal_button_release_event().connect(
        sigc::mem_fun(this, &MyExpander::on_toggle));
    titleEvBox->signal_enter_notify_event().connect(
        sigc::mem_fun(this, &MyExpander::on_enter_leave_title), false);
    titleEvBox->signal_leave_notify_event().connect(
        sigc::mem_fun(this, &MyExpander::on_enter_leave_title), false);
}

bool MyExpander::on_enter_leave_title(GdkEventCrossing *event)
{
    if (is_sensitive()) {
        if (event->type == GDK_ENTER_NOTIFY) {
            titleEvBox->set_state(Gtk::STATE_PRELIGHT);
            queue_draw();
        } else if (event->type == GDK_LEAVE_NOTIFY) {
            titleEvBox->set_state(Gtk::STATE_NORMAL);
            queue_draw();
        }
    }

    return true;
}

bool MyExpander::on_enter_leave_enable(GdkEventCrossing *event)
{
    if (is_sensitive()) {
        if (event->type == GDK_ENTER_NOTIFY) {
            imageEvBox->set_state(Gtk::STATE_PRELIGHT);
            queue_draw();
        } else if (event->type == GDK_LEAVE_NOTIFY) {
            imageEvBox->set_state(Gtk::STATE_NORMAL);
            queue_draw();
        }
    }

    return true;
}

void MyExpander::updateStyle()
{
    updateVScrollbars(options.hideTPVScrollbar);

// GTK318
#if GTK_MAJOR_VERSION == 3 && GTK_MINOR_VERSION < 20
    headerHBox->set_spacing(2);
    headerHBox->set_border_width(1);
    set_spacing(0);
    set_border_width(0);
#endif
    // GTK318
}

void MyExpander::updateVScrollbars(bool hide)
{
    if (hide) {
        get_style_context()->remove_class("withScrollbar");
    } else {
        get_style_context()->add_class("withScrollbar");
    }
}

void MyExpander::setLevel(int level)
{
    if (expBox) {
        expBox->setLevel(level);
    }
}

void MyExpander::setLabel(Glib::ustring newLabel)
{
    if (label) {
        label->set_markup(Glib::ustring("<b>") + escapeHtmlChars(newLabel) +
                          Glib::ustring("</b>"));
    }
}

void MyExpander::setLabel(Gtk::Widget *newWidget)
{
    if (headerWidget) {
        removeIfThere(headerHBox, headerWidget, false);
        headerHBox->pack_start(*newWidget, Gtk::PACK_EXPAND_WIDGET, 0);
    }
}

bool MyExpander::get_inconsistent() { return inconsistent; }

void MyExpander::set_inconsistent(bool isInconsistent)
{
    if (inconsistent != isInconsistent) {
        inconsistent = isInconsistent;

        if (useEnabled) {
            if (isInconsistent) {
                statusImage->set(inconsistentImage->surface);
            } else {
                if (enabled) {
                    statusImage->set(enabledImage->surface);
                } else {
                    statusImage->set(disabledImage->surface);
                }
            }
        }
    }
}

bool MyExpander::getUseEnabled() { return useEnabled; }

bool MyExpander::getEnabled() { return enabled; }

void MyExpander::setEnabled(bool isEnabled)
{
    if (isEnabled != enabled) {
        if (useEnabled) {
            if (enabled) {
                enabled = false;

                if (!inconsistent) {
                    statusImage->set(disabledImage->surface);
                    message.emit();
                }
            } else {
                enabled = true;

                if (!inconsistent) {
                    statusImage->set(enabledImage->surface);
                    message.emit();
                }
            }
        }
    }

    if (useEnabled) {
        if (overlay_label_) {
            overlay_label_->set_visible(!enabled);
        }
        if (headerWidget) {
            headerWidget->set_opacity(enabled ? 1
                                              : MyExpander_disabled_opacity);
        }
        if (label) {
            label->set_opacity(enabled ? 1 : MyExpander_disabled_opacity);
        }
    }
}

void MyExpander::setEnabledTooltipMarkup(Glib::ustring tooltipMarkup)
{
    if (useEnabled) {
        statusImage->set_tooltip_markup(tooltipMarkup);
    }
}

void MyExpander::setEnabledTooltipText(Glib::ustring tooltipText)
{
    if (useEnabled) {
        statusImage->set_tooltip_text(tooltipText);
    }
}

void MyExpander::set_expanded(bool expanded)
{
    if (!expBox) {
        return;
    }

    bool isVisible = expBox->is_visible();

    if (isVisible == expanded) {
        return;
    }

    if (!useEnabled) {
        if (expanded) {
            statusImage->set(openedImage->surface);
        } else {
            statusImage->set(closedImage->surface);
        }
    }

    if (expanded) {
        expBox->showBox();
    } else {
        expBox->hideBox();
    }
}

bool MyExpander::get_expanded()
{
    return expBox ? expBox->get_visible() : false;
}

namespace {

class DisablerBox: public Gtk::EventBox {
public:
    DisablerBox(): Gtk::EventBox() { set_name("ExpanderBox"); }

    bool on_draw(const ::Cairo::RefPtr<Cairo::Context> &cr)
    {
        Glib::RefPtr<Gtk::StyleContext> style = get_style_context();
        cr->set_antialias(Cairo::ANTIALIAS_NONE);
        Gdk::RGBA c = style->get_color(Gtk::STATE_FLAG_INSENSITIVE);
        cr->set_source_rgba(c.get_red() / 2, c.get_green() / 2,
                            c.get_blue() / 2, 0.5);
        cr->paint();

        return true;
    }
};

} // namespace

void MyExpander::add(Gtk::Container &widget, bool setChild)
{
    if (setChild) {
        child = &widget;
    }
    overlay_ = Gtk::manage(new Gtk::Overlay());
    expBox = Gtk::manage(new ExpanderBox(child));
    expBox->add(widget);

    if (useEnabled && options.toolpanels_disable) {
        overlay_->add(*expBox);
        overlay_label_ = Gtk::manage(new DisablerBox());
        overlay_label_->property_halign() = Gtk::ALIGN_FILL;
        overlay_label_->property_valign() = Gtk::ALIGN_FILL;
        overlay_label_->property_margin() = 2;
        overlay_->add_overlay(*overlay_label_);
        pack_start(*overlay_, Gtk::PACK_SHRINK, 0);
    } else {
        pack_start(*expBox, Gtk::PACK_SHRINK, 0);
    }

    widget.show();
    expBox->hideBox();
}

bool MyExpander::on_toggle(GdkEventButton *event)
{
    if (flushEvent) {
        flushEvent = false;
        return false;
    }

    if (!expBox || event->button != 1) {
        return false;
    }

    bool isVisible = expBox->is_visible();

    if (!useEnabled) {
        if (isVisible) {
            statusImage->set(closedImage->surface);
        } else {
            statusImage->set(openedImage->surface);
        }
    }

    if (isVisible) {
        expBox->hideBox();
    } else {
        expBox->showBox();
    }

    return false;
}

// used to connect a function to the enabled_toggled signal
MyExpander::type_signal_enabled_toggled MyExpander::signal_enabled_toggled()
{
    return message;
}

// internal use ; when the user clicks on the toggle button, it calls this
// method that will emit an enabled_change event
bool MyExpander::on_enabled_change(GdkEventButton *event)
{
    if (event->button == 1) {
        if (enabled) {
            enabled = false;
            statusImage->set(disabledImage->surface);
        } else {
            enabled = true;
            statusImage->set(enabledImage->surface);
        }

        if (overlay_label_) {
            overlay_label_->set_visible(!enabled);
        }

        if (headerWidget) {
            headerWidget->set_opacity(enabled ? 1.0
                                              : MyExpander_disabled_opacity);
        }
        if (label) {
            label->set_opacity(enabled ? 1.0 : MyExpander_disabled_opacity);
        }

        message.emit();
        flushEvent = true;
    }

    return false;
}

/*
 *
 * Derived class of some widgets to properly handle the scroll wheel ;
 * the user has to use the Shift key to be able to change the widget's value,
 * otherwise the mouse wheel will scroll the editor's tabs content.
 *
 */
MyScrolledWindow::MyScrolledWindow() {}

bool MyScrolledWindow::on_scroll_event(GdkEventScroll *event)
{
    if (!options.hideTPVScrollbar) {
        Gtk::ScrolledWindow::on_scroll_event(event);
        return true;
    }

    Glib::RefPtr<Gtk::Adjustment> adjust = get_vadjustment();
    Gtk::Scrollbar *scroll = get_vscrollbar();

    if (adjust && scroll) {
        const double upperBound = adjust->get_upper();
        const double lowerBound = adjust->get_lower();
        double value = adjust->get_value();
        double step = adjust->get_step_increment();

        if (event->direction == GDK_SCROLL_DOWN) {
            const double value2 =
                art::engine::min<double>(value + step, upperBound);

            if (value2 != value) {
                scroll->set_value(value2);
            }
        } else if (event->direction == GDK_SCROLL_UP) {
            const double value2 =
                art::engine::max<double>(value - step, lowerBound);

            if (value2 != value) {
                scroll->set_value(value2);
            }
        } else if (event->direction == GDK_SCROLL_SMOOTH) {
#ifdef __APPLE__
            const auto incr = event->delta_y;
#else
            const auto incr = event->delta_y * step;
#endif // __APPLE__
            const double value2 =
                art::engine::LIM<double>(value + incr, lowerBound, upperBound);

            if (value2 != value) {
                scroll->set_value(value2);
            }
        }
    }

    return true;
}

void MyScrolledWindow::get_preferred_width_vfunc(int &minimum_width,
                                                 int &natural_width) const
{
    natural_width = minimum_width = 100 * 1;
}

void MyScrolledWindow::get_preferred_height_vfunc(int &minimum_height,
                                                  int &natural_height) const
{
    natural_height = minimum_height = 50 * 1;
}

void MyScrolledWindow::get_preferred_height_for_width_vfunc(
    int width, int &minimum_height, int &natural_height) const
{
    natural_height = minimum_height = 50 * 1;
}

/*
 *
 * Derived class of some widgets to properly handle the scroll wheel ;
 * the user has to use the Shift key to be able to change the widget's value,
 * otherwise the mouse wheel will scroll the toolbar.
 *
 */
MyScrolledToolbar::MyScrolledToolbar()
{
    set_policy(Gtk::POLICY_EXTERNAL, Gtk::POLICY_NEVER);
    get_style_context()->add_class("scrollableToolbar");

    // Works fine with Gtk 3.22, but a a custom made get_preferred_height had to
    // be created as a workaround taken from the official Gtk3.22 source code
    // set_propagate_natural_height(true);
}

bool MyScrolledToolbar::on_scroll_event(GdkEventScroll *event)
{
    Glib::RefPtr<Gtk::Adjustment> adjust = get_hadjustment();
    Gtk::Scrollbar *scroll = get_hscrollbar();

    if (adjust && scroll) {
        double upper = adjust->get_upper();
        double lower = adjust->get_lower();
        double value = adjust->get_value();
        double step = adjust->get_step_increment() * 2;
        double value2 = 0.;

        //        printf("MyScrolledToolbar::on_scroll_event / delta_x=%.5f,
        //        delta_y=%.5f, direction=%d, type=%d, send_event=%d\n",
        //                event->delta_x, event->delta_y, (int)event->direction,
        //                (int)event->type, event->send_event);

        if (event->direction == GDK_SCROLL_DOWN) {
            value2 = art::engine::min<double>(value + step, upper);
            if (value2 != value) {
                scroll->set_value(value2);
            }
        } else if (event->direction == GDK_SCROLL_UP) {
            value2 = art::engine::max<double>(value - step, lower);
            if (value2 != value) {
                scroll->set_value(value2);
            }
        } else if (event->direction == GDK_SCROLL_SMOOTH) {
            if (event->delta_x) { // if the user use a pad, it can scroll
                                  // horizontally
                value2 = art::engine::LIM<double>(
                    value + (event->delta_x > 0 ? 30 : -30), lower, upper);
            } else if (event->delta_y) {
                value2 = art::engine::LIM<double>(
                    value + (event->delta_y > 0 ? 30 : -30), lower, upper);
            }
            if (value2 != value) {
                scroll->set_value(value2);
            }
        }
    }

    return true;
}

void MyScrolledToolbar::get_preferred_height_vfunc(int &minimumHeight,
                                                   int &naturalHeight) const
{
    int currMinHeight = 0;
    int currNatHeight = 0;
    std::vector<const Widget *> childs = get_children();
    minimumHeight = naturalHeight = 0;

    for (auto child : childs) {
        if (child->is_visible()) {
            child->get_preferred_height(currMinHeight, currNatHeight);
            minimumHeight = art::engine::max(currMinHeight, minimumHeight);
            naturalHeight = art::engine::max(currNatHeight, naturalHeight);
        }
    }
}

MyComboBoxText::MyComboBoxText(bool has_entry): Gtk::ComboBoxText(has_entry)
{
    minimumWidth = naturalWidth = 70;
    Gtk::CellRendererText *cellRenderer =
        dynamic_cast<Gtk::CellRendererText *>(get_first_cell());
    cellRenderer->property_ellipsize() = Pango::ELLIPSIZE_MIDDLE;
    add_events(Gdk::SCROLL_MASK | Gdk::SMOOTH_SCROLL_MASK);
}

bool MyComboBoxText::on_scroll_event(GdkEventScroll *event)
{

    //    printf("MyComboboxText::on_scroll_event / delta_x=%.5f, delta_y=%.5f,
    //    direction=%d, type=%d, send_event=%d\n",
    //            event->delta_x, event->delta_y, (int)event->direction,
    //            (int)event->type, event->send_event);
    // If Shift is pressed, the widget is modified
    if (event->state & GDK_SHIFT_MASK) {
        Gtk::ComboBoxText::on_scroll_event(event);
        return true;
    }

    // ... otherwise the scroll event is sent back to an upper level
    return false;
}

void MyComboBoxText::setPreferredWidth(int minimum_width, int natural_width)
{
    if (natural_width == -1 && minimum_width == -1) {
        naturalWidth = minimumWidth = 70 * 1;
    } else if (natural_width == -1) {
        naturalWidth = minimumWidth = minimum_width;
    } else if (minimum_width == -1) {
        naturalWidth = natural_width;
        minimumWidth = art::engine::max(naturalWidth / 2, 20);
        minimumWidth = art::engine::min(naturalWidth, minimumWidth);
    } else {
        naturalWidth = natural_width;
        minimumWidth = minimum_width;
    }
}

void MyComboBoxText::get_preferred_width_vfunc(int &minimum_width,
                                               int &natural_width) const
{
    natural_width = art::engine::max(naturalWidth, 10 * 1);
    minimum_width = art::engine::max(minimumWidth, 10 * 1);
}
void MyComboBoxText::get_preferred_width_for_height_vfunc(
    int height, int &minimum_width, int &natural_width) const
{
    natural_width = art::engine::max(naturalWidth, 10 * 1);
    minimum_width = art::engine::max(minimumWidth, 10 * 1);
}

MyComboBox::MyComboBox()
{
    minimumWidth = naturalWidth = 70 * 1;
}

bool MyComboBox::on_scroll_event(GdkEventScroll *event)
{

    // If Shift is pressed, the widget is modified
    if (event->state & GDK_SHIFT_MASK) {
        Gtk::ComboBox::on_scroll_event(event);
        return true;
    }

    // ... otherwise the scroll event is sent back to an upper level
    return false;
}

void MyComboBox::setPreferredWidth(int minimum_width, int natural_width)
{
    if (natural_width == -1 && minimum_width == -1) {
        naturalWidth = minimumWidth = 70 * 1;
    } else if (natural_width == -1) {
        naturalWidth = minimumWidth = minimum_width;
    } else if (minimum_width == -1) {
        naturalWidth = natural_width;
        minimumWidth = art::engine::max(naturalWidth / 2, 20);
        minimumWidth = art::engine::min(naturalWidth, minimumWidth);
    } else {
        naturalWidth = natural_width;
        minimumWidth = minimum_width;
    }
}

void MyComboBox::get_preferred_width_vfunc(int &minimum_width,
                                           int &natural_width) const
{
    natural_width = art::engine::max(naturalWidth, 10 * 1);
    minimum_width = art::engine::max(minimumWidth, 10 * 1);
}
void MyComboBox::get_preferred_width_for_height_vfunc(int height,
                                                      int &minimum_width,
                                                      int &natural_width) const
{
    natural_width = art::engine::max(naturalWidth, 10 * 1);
    minimum_width = art::engine::max(minimumWidth, 10 * 1);
}

MySpinButton::MySpinButton()
{
    Gtk::Border border;
    border.set_bottom(0);
    border.set_top(0);
    border.set_left(3);
    border.set_right(3);
    set_inner_border(border);
    set_numeric(true);
    set_wrap(false);
    set_alignment(Gtk::ALIGN_END);
}

void MySpinButton::updateSize()
{
    double vMin, vMax;
    int maxAbs;
    unsigned int digits, digits2;
    unsigned int maxLen;

    get_range(vMin, vMax);

    digits = get_digits();
    maxAbs = (int)(fmax(fabs(vMin), fabs(vMax)) + 0.000001);

    if (maxAbs == 0) {
        digits2 = 1;
    } else {
        digits2 = (int)(log10(double(maxAbs)) + 0.000001);
        digits2++;
    }

    maxLen = digits + digits2 + (vMin < 0 ? 1 : 0) + (digits > 0 ? 1 : 0);
    set_max_length(maxLen);
    set_width_chars(maxLen);
    set_max_width_chars(maxLen);
}

bool MySpinButton::on_key_press_event(GdkEventKey *event)
{
    double vMin, vMax;
    get_range(vMin, vMax);

    if ((event->string[0] >= 'a' && event->string[0] <= 'z') ||
        (event->string[0] >= 'A' && event->string[0] <= 'Z') ||
        event->string[0] == '+' || (event->string[0] == '-' && vMin >= 0) ||
        event->string[0] == '=' || event->string[0] == '_') {
        return false;
    } else {
        if (event->string[0] == ',') {
            event->keyval = GDK_KEY_period;
            event->string[0] = '.';
        }

        return Gtk::Widget::on_key_press_event(event);
    }
}

bool MySpinButton::on_scroll_event(GdkEventScroll *event)
{
    // If Shift is pressed, the widget is modified
    if (event->state & GDK_SHIFT_MASK) {
        Gtk::SpinButton::on_scroll_event(event);
        return true;
    }

    // ... otherwise the scroll event is sent back to an upper level
    return false;
}

bool MyHScale::on_scroll_event(GdkEventScroll *event)
{

    //    printf("MyHScale::on_scroll_event / delta_x=%.5f, delta_y=%.5f,
    //    direction=%d, type=%d, send_event=%d\n",
    //            event->delta_x, event->delta_y, (int)event->direction,
    //            (int)event->type, event->send_event);
    // If Shift is pressed, the widget is modified
    if (event->state & GDK_SHIFT_MASK) {
        Gtk::HScale::on_scroll_event(event);
        return true;
    }

    // ... otherwise the scroll event is sent back to an upper level
    return false;
}

bool MyHScale::on_key_press_event(GdkEventKey *event)
{

    if (event->string[0] == '+' || event->string[0] == '-') {
        return false;
    } else {
        return Gtk::Widget::on_key_press_event(event);
    }
}

void updateFolderIconTheme()
{
    const auto src = Glib::build_filename(options.ART_base_dir, "images",
                                          "icons", "ART-folders");
    const auto root = Glib::build_filename(options.user_config_dir, "icons");
    const auto dst = Glib::build_filename(root, "ART-folders");
    const auto dst_places = Glib::build_filename(dst, "scalable", "places");
    const auto src_places = Glib::build_filename(src, "scalable", "places");
    try {
        g_mkdir_with_parents(dst_places.c_str(), 0755);
        Glib::file_set_contents(
            Glib::build_filename(dst, "index.theme"),
            Glib::file_get_contents(Glib::build_filename(src, "index.theme")));
        auto re = Glib::Regex::create("#2a7fff", Glib::REGEX_CASELESS); // the magic color
        Glib::Dir d(src_places);
        for (const auto &name : d) {
            Glib::ustring svg = Glib::file_get_contents(
                Glib::build_filename(src_places, name));
            Glib::file_set_contents(
                Glib::build_filename(dst_places, name),
                re->replace(svg, 0, options.svg_color,
                            Glib::RegexMatchFlags()));
        }
    } catch (Glib::Error &e) {
        std::cerr << "ERROR: cannot update the folder icon theme: "
                  << e.what() << std::endl;
        return;
    }

    auto theme = Gtk::IconTheme::get_default();
    bool found = false;
    for (const auto &p : theme->get_search_path()) {
        if (p == root) {
            found = true;
            break;
        }
    }
    if (!found) {
        theme->append_search_path(root);
    }
    auto settings = Gtk::Settings::get_default();
    if (settings->property_gtk_icon_theme_name() == "ART-folders") {
        // force a reload of the icons and of the widgets showing them
        settings->property_gtk_icon_theme_name() = "hicolor";
    }
    settings->property_gtk_icon_theme_name() = "ART-folders";
}


MyFileChooserButton::MyFileChooserButton(const Glib::ustring &title,
                                         Gtk::FileChooserAction action)
    : title_(title), action_(action), lbl_("", Gtk::ALIGN_START),
      show_hidden_(false)
{
    lbl_.set_ellipsize(Pango::ELLIPSIZE_MIDDLE);
    lbl_.set_justify(Gtk::JUSTIFY_LEFT);
    set_none();
    box_.pack_start(lbl_, true, true);
    Gtk::Image *img = Gtk::manage(new RTImage("folder-open-small.svg"));
    box_.pack_start(*Gtk::manage(new Gtk::VSeparator()), false, false, 5);
    box_.pack_start(*img, false, false);
    box_.show_all_children();
    add(box_);
    signal_clicked().connect(
        sigc::mem_fun(*this, &MyFileChooserButton::show_chooser));

    if (GTK_MINOR_VERSION < 20) {
        set_border_width(2); // margin doesn't work on GTK < 3.20
    }

    set_name("MyFileChooserButton");
}

void MyFileChooserButton::show_chooser()
{
    Gtk::FileChooserDialog dlg(getToplevelWindow(this), title_, action_);
    dlg.add_button(M("GENERAL_CANCEL"), Gtk::RESPONSE_CANCEL);
    dlg.add_button(M(action_ == Gtk::FILE_CHOOSER_ACTION_SAVE ? "GENERAL_SAVE"
                                                              : "GENERAL_OPEN"),
                   Gtk::RESPONSE_OK);
    dlg.set_filename(filename_);
    for (auto &f : file_filters_) {
        dlg.add_filter(f);
    }
    if (cur_filter_) {
        dlg.set_filter(cur_filter_);
    }
    for (auto &f : shortcut_folders_) {
        dlg.add_shortcut_folder(f);
    }
    if (!current_folder_.empty()) {
        dlg.set_current_folder(current_folder_);
    }
    dlg.set_show_hidden(show_hidden_);
    int res = dlg.run();
    if (res == Gtk::RESPONSE_OK) {
        filename_ = dlg.get_filename();
        current_folder_ = dlg.get_current_folder();
        lbl_.set_label(Glib::path_get_basename(filename_));
        selection_changed_.emit();
    }
}

sigc::signal<void> &MyFileChooserButton::signal_selection_changed()
{
    return selection_changed_;
}

sigc::signal<void> &MyFileChooserButton::signal_file_set()
{
    return selection_changed_;
}

std::string MyFileChooserButton::get_filename() const { return filename_; }

bool MyFileChooserButton::set_filename(const std::string &filename)
{
    filename_ = filename;
    if (Glib::file_test(filename_, Glib::FILE_TEST_EXISTS)) {
        lbl_.set_label(Glib::path_get_basename(filename_));
    } else {
        set_none();
    }
    return true;
}

void MyFileChooserButton::add_filter(
    const Glib::RefPtr<Gtk::FileFilter> &filter)
{
    file_filters_.push_back(filter);
}

void MyFileChooserButton::remove_filter(
    const Glib::RefPtr<Gtk::FileFilter> &filter)
{
    auto it = std::find(file_filters_.begin(), file_filters_.end(), filter);
    if (it != file_filters_.end()) {
        file_filters_.erase(it);
    }
}

void MyFileChooserButton::set_filter(
    const Glib::RefPtr<Gtk::FileFilter> &filter)
{
    cur_filter_ = filter;
}

std::vector<Glib::RefPtr<Gtk::FileFilter>> MyFileChooserButton::list_filters()
{
    return file_filters_;
}

bool MyFileChooserButton::set_current_folder(const std::string &filename)
{
    current_folder_ = filename;
    if (action_ == Gtk::FILE_CHOOSER_ACTION_SELECT_FOLDER) {
        set_filename(filename);
    }
    return true;
}

std::string MyFileChooserButton::get_current_folder() const
{
    return current_folder_;
}

bool MyFileChooserButton::add_shortcut_folder(const std::string &folder)
{
    shortcut_folders_.push_back(folder);
    return true;
}

bool MyFileChooserButton::remove_shortcut_folder(const std::string &folder)
{
    auto it =
        std::find(shortcut_folders_.begin(), shortcut_folders_.end(), folder);
    if (it != shortcut_folders_.end()) {
        shortcut_folders_.erase(it);
    }
    return true;
}

void MyFileChooserButton::unselect_all()
{
    filename_ = "";
    set_none();
}

void MyFileChooserButton::unselect_filename(const std::string &filename)
{
    if (filename_ == filename) {
        unselect_all();
    }
}

void MyFileChooserButton::set_show_hidden(bool yes) { show_hidden_ = yes; }

void MyFileChooserButton::set_none()
{
    lbl_.set_label(Glib::ustring("(") + M("GENERAL_NONE") + ")");
}

// For an unknown reason (a bug ?), it doesn't work when action =
// FILE_CHOOSER_ACTION_SELECT_FOLDER !
bool MyFileChooserButton::on_scroll_event(GdkEventScroll *event)
{

    // If Shift is pressed, the widget is modified
    if (event->state & GDK_SHIFT_MASK) {
        Gtk::Button::on_scroll_event(event);
        return true;
    }

    // ... otherwise the scroll event is sent back to an upper level
    return false;
}

void MyFileChooserButton::get_preferred_width_vfunc(int &minimum_width,
                                                    int &natural_width) const
{
    minimum_width = natural_width = 35 * 1;
}
void MyFileChooserButton::get_preferred_width_for_height_vfunc(
    int height, int &minimum_width, int &natural_width) const
{
    minimum_width = natural_width = 35 * 1;
}

TextOrIcon::TextOrIcon(const Glib::ustring &fname, const Glib::ustring &labelTx,
                       const Glib::ustring &tooltipTx)
{

    RTImage *img = Gtk::manage(new RTImage(fname));
    pack_start(*img, Gtk::PACK_SHRINK, 0);
    set_tooltip_markup("<span font_size=\"large\" font_weight=\"bold\">" +
                       labelTx + "</span>\n" + tooltipTx);

    set_name("TextOrIcon");
    show_all();
}

MyImageMenuItem::MyImageMenuItem(Glib::ustring label,
                                 Glib::ustring imageFileName)
{
    box = Gtk::manage(new Gtk::Grid());
    this->label = Gtk::manage(new Gtk::Label(label));
    box->set_orientation(Gtk::ORIENTATION_HORIZONTAL);

    if (!imageFileName.empty()) {
        image = Gtk::manage(new RTImage(imageFileName));
        box->attach_next_to(*image, Gtk::POS_LEFT, 1, 1);
    } else {
        image = nullptr;
    }

    box->attach_next_to(*this->label, Gtk::POS_RIGHT, 1, 1);
    box->set_column_spacing(4);
    box->set_row_spacing(0);
    add(*box);
}

const RTImage *MyImageMenuItem::getImage() const { return image; }

const Gtk::Label *MyImageMenuItem::getLabel() const { return label; }

MyProgressBar::MyProgressBar(int width)
    : w(art::engine::max(width, 10 * 1))
{
}
MyProgressBar::MyProgressBar(): w(200 * 1) {}

void MyProgressBar::setPreferredWidth(int width)
{
    w = art::engine::max(width, 10 * 1);
}

void MyProgressBar::get_preferred_width_vfunc(int &minimum_width,
                                              int &natural_width) const
{
    minimum_width = art::engine::max(w / 2, 50 * 1);
    natural_width = art::engine::max(w, 50 * 1);
    // grow to fit the text, otherwise long strings (e.g. "Ready" with the
    // CPU/GPU times) get truncated, especially with a scaled display
    if (get_show_text()) {
        auto layout = const_cast<MyProgressBar *>(this)->create_pango_layout(
            get_text() + "x");
        int tw = 0, th = 0;
        layout->get_pixel_size(tw, th);
        natural_width = art::engine::max(natural_width, tw);
        minimum_width = art::engine::max(minimum_width, tw);
    }
}

void MyProgressBar::get_preferred_width_for_height_vfunc(
    int height, int &minimum_width, int &natural_width) const
{
    get_preferred_width_vfunc(minimum_width, natural_width);
}

BackBuffer::BackBuffer(): x(0), y(0), w(0), h(0), offset(0, 0), dirty(true) {}
BackBuffer::BackBuffer(int width, int height, Cairo::Format format)
    : x(0), y(0), w(width), h(height), offset(0, 0), dirty(true)
{
    if (w > 0 && h > 0) {
        surface = Cairo::ImageSurface::create(format, w, h);
    } else {
        w = h = 0;
    }
}

void BackBuffer::setDestPosition(int x, int y)
{
    // values will be clamped when used...
    this->x = x;
    this->y = y;
}

void BackBuffer::setSrcOffset(int x, int y)
{
    // values will be clamped when used...
    offset.set(x, y);
}

void BackBuffer::setSrcOffset(const art::engine::Coord &newOffset)
{
    // values will be clamped when used...
    offset = newOffset;
}

void BackBuffer::getSrcOffset(int &x, int &y)
{
    // values will be clamped when used...
    offset.get(x, y);
}

void BackBuffer::getSrcOffset(art::engine::Coord &offset)
{
    // values will be clamped when used...
    offset = this->offset;
}

// Note: newW & newH must be > 0
bool BackBuffer::setDrawRectangle(Glib::RefPtr<Gdk::Window> window,
                                  Gdk::Rectangle &rectangle,
                                  bool updateBackBufferSize)
{
    return setDrawRectangle(window, rectangle.get_x(), rectangle.get_y(),
                            rectangle.get_width(), rectangle.get_height(),
                            updateBackBufferSize);
}

// Note: newW & newH must be > 0
bool BackBuffer::setDrawRectangle(Glib::RefPtr<Gdk::Window> window, int newX,
                                  int newY, int newW, int newH,
                                  bool updateBackBufferSize)
{
    assert(newW && newH);

    bool newSize = (newW > 0 && w != newW) || (newH > 0 && h != newH);

    x = newX;
    y = newY;
    if (newW > 0) {
        w = newW;
    }
    if (newH > 0) {
        h = newH;
    }

    // WARNING: we're assuming that the surface type won't change during all the
    // execution time of RT. I guess it may be wrong when the user change the
    // gfx card display settings!?
    if (((updateBackBufferSize && newSize) || !surface) && window) {
        // allocate a new Surface
        surface.clear(); // ... don't know if this is necessary?
        surface = Cairo::ImageSurface::create(Cairo::FORMAT_RGB24, w, h);
        dirty = true;
    }

    return dirty;
}

// Note: newW & newH must be > 0
bool BackBuffer::setDrawRectangle(Cairo::Format format,
                                  Gdk::Rectangle &rectangle,
                                  bool updateBackBufferSize)
{
    return setDrawRectangle(format, rectangle.get_x(), rectangle.get_y(),
                            rectangle.get_width(), rectangle.get_height(),
                            updateBackBufferSize);
}

// Note: newW & newH must be > 0
bool BackBuffer::setDrawRectangle(Cairo::Format format, int newX, int newY,
                                  int newW, int newH, bool updateBackBufferSize)
{
    assert(newW && newH);

    bool newSize = (newW > 0 && w != newW) || (newH > 0 && h != newH);

    x = newX;
    y = newY;
    if (newW > 0) {
        w = newW;
    }
    if (newH > 0) {
        h = newH;
    }

    // WARNING: we're assuming that the surface type won't change during all the
    // execution time of RT. I guess it may be wrong when the user change the
    // gfx card display settings!?
    if ((updateBackBufferSize && newSize) || !surface) {
        // allocate a new Surface
        surface.clear(); // ... don't know if this is necessary?
        surface = Cairo::ImageSurface::create(format, w, h);
        dirty = true;
    }

    return dirty;
}

/*
 * Copy uint8 RGB raw data to an ImageSurface. We're assuming that the source
 * contains enough data for the given srcX, srcY, srcW, srcH -> no error
 * checking!
 */
void BackBuffer::copyRGBCharData(const unsigned char *srcData, int srcX,
                                 int srcY, int srcW, int srcH, int srcRowStride,
                                 int dstX, int dstY)
{
    unsigned char r, g, b;

    if (!surface) {
        return;
    }

    // printf("copyRGBCharData:    src: (X:%d Y:%d, W:%d H:%d)  /  dst: (X: %d
    // Y:%d)\n", srcX, srcY, srcW, srcH, dstX, dstY);

    unsigned char *dstData = surface->get_data();
    int surfW = surface->get_width();
    int surfH = surface->get_height();

    if (!srcData || dstX >= surfW || dstY >= surfH || srcW <= 0 || srcH <= 0 ||
        srcX < 0 || srcY < 0) {
        return;
    }

    for (int i = 0; i < srcH; ++i) {
        if (dstY + i >= surfH) {
            break;
        }

        const unsigned char *src = srcData + i * srcRowStride;
        unsigned char *dst = dstData + ((dstY + i) * surfW + dstX) * 4;

        for (int j = 0; j < srcW; ++j) {
            if (dstX + j >= surfW) {
                break;
            }

            r = *(src++);
            g = *(src++);
            b = *(src++);

            art::engine::poke255_uc(dst, r, g, b);
        }
    }

    surface->mark_dirty();
}

/*
 * Copy the backbuffer to a Gdk::Window
 */
void BackBuffer::copySurface(Glib::RefPtr<Gdk::Window> window,
                             Gdk::Rectangle *destRectangle)
{
    if (surface && window) {
        // TODO: look out if window can be different on each call, and if not,
        // store a reference to the window
        Cairo::RefPtr<Cairo::Context> crSrc = window->create_cairo_context();
        Cairo::RefPtr<Cairo::Surface> destSurface = crSrc->get_target();

        // compute the source offset
        int offsetX = art::engine::LIM<int>(offset.x, 0, surface->get_width());
        int offsetY = art::engine::LIM<int>(offset.y, 0, surface->get_height());

        // now copy the off-screen Surface to the destination Surface
        Cairo::RefPtr<Cairo::Context> crDest =
            Cairo::Context::create(destSurface);
        crDest->set_line_width(0.);

        if (destRectangle) {
            crDest->set_source(surface, -offsetX + destRectangle->get_x(),
                               -offsetY + destRectangle->get_y());
            int w_ =
                destRectangle->get_width() > 0 ? destRectangle->get_width() : w;
            int h_ = destRectangle->get_height() > 0
                         ? destRectangle->get_height()
                         : h;
            // printf("BackBuffer::copySurface / rectangle1(%d, %d, %d, %d)\n",
            // destRectangle->get_x(), destRectangle->get_y(), w_, h_);
            crDest->rectangle(destRectangle->get_x(), destRectangle->get_y(),
                              w_, h_);
            // printf("BackBuffer::copySurface / rectangle1\n");
        } else {
            crDest->set_source(surface, -offsetX + x, -offsetY + y);
            // printf("BackBuffer::copySurface / rectangle2(%d, %d, %d, %d)\n",
            // x, y, w, h);
            crDest->rectangle(x, y, w, h);
            // printf("BackBuffer::copySurface / rectangle2\n");
        }

        crDest->fill();
    }
}

/*
 * Copy the BackBuffer to another BackBuffer
 */
void BackBuffer::copySurface(BackBuffer *destBackBuffer,
                             Gdk::Rectangle *destRectangle)
{
    if (surface && destBackBuffer) {
        Cairo::RefPtr<Cairo::ImageSurface> destSurface =
            destBackBuffer->getSurface();

        if (!destSurface) {
            return;
        }

        // compute the source offset
        int offsetX = art::engine::LIM<int>(offset.x, 0, surface->get_width());
        int offsetY = art::engine::LIM<int>(offset.y, 0, surface->get_height());

        // now copy the off-screen Surface to the destination Surface
        Cairo::RefPtr<Cairo::Context> crDest =
            Cairo::Context::create(destSurface);
        crDest->set_line_width(0.);

        if (destRectangle) {
            crDest->set_source(surface, -offsetX + destRectangle->get_x(),
                               -offsetY + destRectangle->get_y());
            int w_ =
                destRectangle->get_width() > 0 ? destRectangle->get_width() : w;
            int h_ = destRectangle->get_height() > 0
                         ? destRectangle->get_height()
                         : h;
            // printf("BackBuffer::copySurface / rectangle3(%d, %d, %d, %d)\n",
            // destRectangle->get_x(), destRectangle->get_y(), w_, h_);
            crDest->rectangle(destRectangle->get_x(), destRectangle->get_y(),
                              w_, h_);
            // printf("BackBuffer::copySurface / rectangle3\n");
        } else {
            crDest->set_source(surface, -offsetX + x, -offsetY + y);
            // printf("BackBuffer::copySurface / rectangle4(%d, %d, %d, %d)\n",
            // x, y, w, h);
            crDest->rectangle(x, y, w, h);
            // printf("BackBuffer::copySurface / rectangle4\n");
        }

        crDest->fill();
    }
}

/*
 * Copy the BackBuffer to another Cairo::Surface
 */
void BackBuffer::copySurface(Cairo::RefPtr<Cairo::ImageSurface> destSurface,
                             Gdk::Rectangle *destRectangle)
{
    if (surface && destSurface) {
        // compute the source offset
        int offsetX = art::engine::LIM<int>(offset.x, 0, surface->get_width());
        int offsetY = art::engine::LIM<int>(offset.y, 0, surface->get_height());

        // now copy the off-screen Surface to the destination Surface
        Cairo::RefPtr<Cairo::Context> crDest =
            Cairo::Context::create(destSurface);
        crDest->set_line_width(0.);

        if (destRectangle) {
            crDest->set_source(surface, -offsetX + destRectangle->get_x(),
                               -offsetY + destRectangle->get_y());
            int w_ =
                destRectangle->get_width() > 0 ? destRectangle->get_width() : w;
            int h_ = destRectangle->get_height() > 0
                         ? destRectangle->get_height()
                         : h;
            // printf("BackBuffer::copySurface / rectangle5(%d, %d, %d, %d)\n",
            // destRectangle->get_x(), destRectangle->get_y(), w_, h_);
            crDest->rectangle(destRectangle->get_x(), destRectangle->get_y(),
                              w_, h_);
            // printf("BackBuffer::copySurface / rectangle5\n");
        } else {
            crDest->set_source(surface, -offsetX + x, -offsetY + y);
            // printf("BackBuffer::copySurface / rectangle6(%d, %d, %d, %d)\n",
            // x, y, w, h);
            crDest->rectangle(x, y, w, h);
            // printf("BackBuffer::copySurface / rectangle6\n");
        }

        crDest->fill();
    }
}

/*
 * Copy the BackBuffer to another Cairo::Surface
 */
void BackBuffer::copySurface(Cairo::RefPtr<Cairo::Context> crDest,
                             Gdk::Rectangle *destRectangle)
{
    if (surface && crDest) {
        // compute the source offset
        int offsetX = art::engine::LIM<int>(offset.x, 0, surface->get_width());
        int offsetY = art::engine::LIM<int>(offset.y, 0, surface->get_height());

        // now copy the off-screen Surface to the destination Surface
        // int srcSurfW = surface->get_width();
        // int srcSurfH = surface->get_height();
        // printf("srcSurf:  w: %d, h: %d\n", srcSurfW, srcSurfH);
        crDest->set_line_width(0.);

        if (destRectangle) {
            crDest->set_source(surface, -offsetX + destRectangle->get_x(),
                               -offsetY + destRectangle->get_y());
            int w_ =
                destRectangle->get_width() > 0 ? destRectangle->get_width() : w;
            int h_ = destRectangle->get_height() > 0
                         ? destRectangle->get_height()
                         : h;
            // printf("BackBuffer::copySurface / rectangle7(%d, %d, %d, %d)\n",
            // destRectangle->get_x(), destRectangle->get_y(), w_, h_);
            crDest->rectangle(destRectangle->get_x(), destRectangle->get_y(),
                              w_, h_);
            // printf("BackBuffer::copySurface / rectangle7\n");
        } else {
            crDest->set_source(surface, -offsetX + x, -offsetY + y);
            // printf("BackBuffer::copySurface / rectangle8(%d, %d, %d, %d)\n",
            // x, y, w, h);
            crDest->rectangle(x, y, w, h);
            // printf("BackBuffer::copySurface / rectangle8\n");
        }

        crDest->fill();
    }
}

void setTreeViewCssProvider(Gtk::TreeView *tree)
{
    auto p = Gtk::CssProvider::create();
    p->load_from_data(
        "* { background-image: none; border-color: rgba(0,0,0,0); }");
    tree->get_style_context()->add_provider(p,
                                            GTK_STYLE_PROVIDER_PRIORITY_USER);
}

namespace {

class GUIColorConversion {
public:
    GUIColorConversion(): ok_(false) {}

    void init()
    {
        ok_ = false;
        cmsHPROFILE monitor =
            art::engine::ICCStore::getInstance()->getActiveMonitorProfile();
        if (monitor) {
            art::engine::Mat33<float> m, mi;
            if (art::engine::ICCStore::getProfileMatrix(monitor, m) &&
                art::engine::inverse(m, mi)) {
                m_ = art::engine::dot_product(mi, art::engine::xyz_sRGB);
                ok_ = true;
            }
        }
    }

    void operator()(int &r, int &g, int &b)
    {
        if (ok_) {
            float rr = r / 255.f;
            float gg = g / 255.f;
            float bb = b / 255.f;
            (*this)(rr, gg, bb);
            r = art::engine::LIM(rr * 255.f, 0.f, 255.f);
            g = art::engine::LIM(gg * 255.f, 0.f, 255.f);
            b = art::engine::LIM(bb * 255.f, 0.f, 255.f);
        }
    }

    void operator()(float &r, float &g, float &b)
    {
        if (ok_) {
            v_[0] = gam(r);
            v_[1] = gam(g);
            v_[2] = gam(b);
            v_ = art::engine::dot_product(m_, v_);
            r = igam(v_[0]);
            g = igam(v_[1]);
            b = igam(v_[2]);
        }
    }

    void operator()(double &r, double &g, double &b)
    {
        if (ok_) {
            float rr = r;
            float gg = g;
            float bb = b;
            (*this)(rr, gg, bb);
            r = rr;
            g = gg;
            b = bb;
        }
    }

private:
    float gam(float x)
    {
        x = art::engine::LIM01(x);
        return art::engine::Color::igammatab_srgb1[x * 65535.f];
    }

    float igam(float x)
    {
        x = art::engine::LIM01(x);
        return art::engine::Color::gammatab_srgb1[x * 65535.f];
    }

    bool ok_;
    art::engine::Mat33<float> m_;
    art::engine::Vec3<float> v_;
};

GUIColorConversion guiconv;

} // namespace

void getGUIColor(int &r, int &g, int &b) { guiconv(r, g, b); }

void getGUIColor(float &r, float &g, float &b) { guiconv(r, g, b); }

void getGUIColor(double &r, double &g, double &b) { guiconv(r, g, b); }

bool getSystemDefaultMonitorProfile(GdkWindow *rootwin, Glib::ustring &defprof,
                                    Glib::ustring &defprofname)
{
    if (art::engine::Settings::color_mgmt_mode ==
        art::engine::Settings::ColorManagementMode::APPLICATION) {
#ifdef WIN32
        HDC hDC = GetDC(nullptr);

        if (hDC != nullptr) {
            if (SetICMMode(hDC, ICM_ON)) {
                char profileName[MAX_PATH + 1];
                DWORD profileLength = MAX_PATH;

                if (GetICMProfileA(hDC, &profileLength, profileName)) {
                    defprof = Glib::ustring(profileName);
                    defprofname = Glib::path_get_basename(defprof);
                    size_t pos = defprofname.rfind(".");

                    if (pos != Glib::ustring::npos) {
                        defprofname = defprofname.substr(0, pos);
                    }

                    defprof = Glib::ustring("file:") + defprof;
                    return true;
                }

                // might fail if e.g. the monitor has no profile
            }

            ReleaseDC(NULL, hDC);
        }

#elif !defined(__APPLE__)
        // taken from geeqie (image.c) and adapted
        // Originally licensed as GPL v2+, with the following copyright:
        // * Copyright (C) 2006 John Ellis
        // * Copyright (C) 2008 - 2016 The Geeqie Team
        //
        guchar *prof = nullptr;
        gint proflen;
        GdkAtom type = GDK_NONE;
        gint format = 0;

        if (gdk_property_get(rootwin, gdk_atom_intern("_ICC_PROFILE", FALSE),
                             GDK_NONE, 0, 64 * 1024 * 1024, FALSE, &type,
                             &format, &proflen, &prof) &&
            proflen > 0) {
            cmsHPROFILE p = cmsOpenProfileFromMem(prof, proflen);

            if (p) {
                defprofname = "from GDK";
                {
                    auto mlu = static_cast<const cmsMLU *>(
                        cmsReadTag(p, cmsSigProfileDescriptionTag));
                    if (mlu) {
                        auto sz = cmsMLUgetASCII(mlu, "en", "US", nullptr, 0);
                        if (sz > 0) {
                            std::vector<char> buf(sz);
                            cmsMLUgetASCII(mlu, "en", "US", &buf[0], sz);
                            buf.back() = 0; // sanity
                            defprofname = std::string(&buf[0]);
                        }
                    }
                }

                defprof = Glib::build_filename(options.user_config_dir,
                                               "GDK_ICC_PROFILE.icc");

                if (cmsSaveProfileToFile(p, defprof.c_str())) {
                    cmsCloseProfile(p);

                    if (prof) {
                        g_free(prof);
                    }

                    defprof = Glib::ustring("file:") + defprof;
                    return true;
                }
            }
        }

        if (prof) {
            g_free(prof);
        }
#endif // WIN / LINUX
    }
    return false;
}

void initGUIColorManagement()
{
    Glib::ustring defprof;
    Glib::ustring defprofname;
    if (art::engine::Settings::color_mgmt_mode ==
        art::engine::Settings::ColorManagementMode::APPLICATION) {
        GdkWindow *rootwin =
            gdk_screen_get_root_window(gdk_screen_get_default());
        if (options.rtSettings.autoMonitorProfile) {
            if (!getSystemDefaultMonitorProfile(rootwin, defprof,
                                                defprofname)) {
                defprof = "";
                defprofname = "";
            }
        } else {
            defprof = defprofname = options.rtSettings.monitorProfile;
        }
        art::engine::ICCStore::getInstance()->setDefaultMonitorProfileName(
            defprof);
    } else {
        auto p = art::engine::ICCStore::getInstance()->getActiveMonitorProfile();
        if (p) {
            defprof = art::engine::ICCStore::getProfileTag(
                p, cmsSigProfileDescriptionTag);
            int n = defprof.size() - 9;
            if (n > 0 && defprof.substr(n) == " (ICC V4)") {
                defprofname = defprof.substr(0, n);
            } else {
                defprofname = defprof;
            }
        }
    }
    if (options.rtSettings.verbose) {
        if (defprof.empty()) {
            printf("No default monitor profile specified\n");
        } else {
            printf("Found default monitor profile: %s\n", defprofname.c_str());
        }
    }
    guiconv.init();
}

guint getKeyval(GdkEventKey *event, bool consider_shift)
{
    auto res = event->keyval;
    if (event->state & GDK_MODIFIER_MASK) {
        GdkKeymap *km = gdk_keymap_get_default();
        GdkKeymapKey key{event->hardware_keycode, 0,
                         consider_shift && (event->state & GDK_SHIFT_MASK) ? 1
                                                                           : 0};
        auto r = gdk_keymap_lookup_key(km, &key);
        if (r) {
            res = r;
        }
    }
    return res;
}


MyFontChooser::MyFontChooser(Gtk::Window& parent, const Glib::ustring& initial_font):
    Gtk::Dialog(M("FONTCHOOSER_TITLE"), parent, true),
    m_adjustment(Gtk::Adjustment::create(12.0, 1.0, 100.0, 1.0, 5.0, 0.0)),
    use_size_(true)
{
    set_default_size(400, 500);

    m_refModel = Gtk::ListStore::create(m_columns);
    m_treeView.set_model(m_refModel);
    m_treeView.append_column(M("FONTCHOOSER_FAMILY"), m_columns.m_col_name);

    auto families = parent.get_pango_context()->list_families();
    std::vector<Glib::ustring> fontnames;
    fontnames.reserve(families.size());
    for (const auto& family : families) {
        fontnames.push_back(family->get_name());
    }
    std::sort(fontnames.begin(), fontnames.end());
    for (const auto &n : fontnames) {
        auto row = *(m_refModel->append());
        row[m_columns.m_col_name] = n;
    }

    m_scrolledWindow.set_policy(Gtk::POLICY_AUTOMATIC, Gtk::POLICY_AUTOMATIC);
    m_scrolledWindow.add(m_treeView);
    get_content_area()->pack_start(m_scrolledWindow, Gtk::PACK_EXPAND_WIDGET);

    Gtk::Box *sizeBox = Gtk::manage(new Gtk::HBox());
    Gtk::Label *sizeLabel = Gtk::manage(new Gtk::Label(M("FONTCHOOSER_SIZE") + ": "));
        
    m_spinButton.set_adjustment(m_adjustment);
    m_spinButton.set_numeric(true);

    sizeBox->pack_start(*Gtk::manage(new Gtk::Label("")), Gtk::PACK_EXPAND_WIDGET);
    sizeBox->pack_start(*sizeLabel, Gtk::PACK_SHRINK);
    sizeBox->pack_start(m_spinButton, Gtk::PACK_SHRINK);
    get_content_area()->pack_start(*sizeBox, Gtk::PACK_SHRINK, 10);

    m_previewLabel.set_text(M("FONTCHOOSER_PREVIEW_TEXT"));
    get_content_area()->pack_start(m_previewLabel, Gtk::PACK_SHRINK, 10);

    add_button(M("GENERAL_OK"), Gtk::RESPONSE_OK);
    add_button(M("GENERAL_CANCEL"), Gtk::RESPONSE_CANCEL);

    m_treeView.get_selection()->signal_changed().connect(
        sigc::mem_fun(*this, &MyFontChooser::update_preview));
    m_spinButton.signal_value_changed().connect(
        sigc::mem_fun(*this, &MyFontChooser::update_preview));

    set_initial_state(initial_font);
    show_all_children();
}


Glib::ustring MyFontChooser::get_selected_font() const
{
    Pango::FontDescription desc;
    desc.set_family(m_selectedFamily);
    if (use_size_) {
        desc.set_size(m_spinButton.get_value() * Pango::SCALE);
    }
    return desc.to_string();
}


void MyFontChooser::set_use_size(bool yes)
{
    use_size_ = yes;
    m_spinButton.set_visible(yes);
}


void MyFontChooser::set_initial_state(const Glib::ustring& font_str)
{
    Pango::FontDescription desc(font_str);
    m_selectedFamily = desc.get_family();
    m_spinButton.set_value(desc.get_size() / (double)Pango::SCALE);

    auto children = m_refModel->children();
    for (auto iter = children.begin(); iter != children.end(); ++iter) {
        if ((*iter)[m_columns.m_col_name] == m_selectedFamily) {
            m_treeView.get_selection()->select(iter);
            m_treeView.scroll_to_row(m_refModel->get_path(iter));
            break;
        }
    }
}


void MyFontChooser::update_preview()
{
    auto iter = m_treeView.get_selection()->get_selected();
    if (iter) {
        m_selectedFamily = (*iter)[m_columns.m_col_name];
        Pango::FontDescription desc;
        desc.set_family(m_selectedFamily);
        desc.set_size(m_spinButton.get_value() * Pango::SCALE);
        m_previewLabel.override_font(desc);
    }
}


MyFontButton::MyFontButton():
    m_selected_font("Sans 12"),
    use_size_(true)
{
    update_button_label();
    signal_clicked().connect(sigc::mem_fun(*this, &MyFontButton::on_btn_clicked));
}


void MyFontButton::set_font_name(const Glib::ustring& font_name)
{
    m_selected_font = font_name;
    update_button_label();
}


Glib::ustring MyFontButton::get_font_name() const
{
    return m_selected_font;
}


void MyFontButton::update_button_label()
{
    set_label(m_selected_font);
    // Pango::FontDescription desc(m_selected_font);
    // override_font(desc);
}

void MyFontButton::on_btn_clicked()
{
    Gtk::Window *parent = dynamic_cast<Gtk::Window*>(this->get_toplevel());
    if (!parent) {
        return;
    }

    MyFontChooser dialog(*parent, m_selected_font);
    dialog.set_use_size(use_size_);
        
    int result = dialog.run();

    if (result == Gtk::RESPONSE_OK) {
        m_selected_font = dialog.get_selected_font();
        update_button_label();
        m_signal_font_set.emit();
    }
        
    dialog.hide();
}


//-----------------------------------------------------------------------------
// SearchableTreeCombo
//-----------------------------------------------------------------------------

SearchableTreeCombo::SearchableTreeCombo():
    minimumWidth_(70),
    naturalWidth_(70),
    textColumn_(nullptr),
    box_(Gtk::ORIENTATION_VERTICAL, 4)
{
    // button contents: label + arrow
    if (get_child()) {
        remove();
    }
    auto *hb = Gtk::manage(new Gtk::Box(Gtk::ORIENTATION_HORIZONTAL, 4));
    label_.set_halign(Gtk::ALIGN_START);
    label_.set_ellipsize(Pango::ELLIPSIZE_MIDDLE);
    label_.set_width_chars(1);
    hb->pack_start(label_, Gtk::PACK_EXPAND_WIDGET);
    hb->pack_end(*Gtk::manage(new Gtk::Image("pan-down-symbolic",
                                             Gtk::ICON_SIZE_BUTTON)),
                 Gtk::PACK_SHRINK);
    // internal padding, to match the height of a regular combo box
    hb->set_margin_top(2);
    hb->set_margin_bottom(2);
    add(*hb);
    hb->show_all();

    scroll_.set_policy(Gtk::POLICY_NEVER, Gtk::POLICY_AUTOMATIC);
    scroll_.set_min_content_width(320);
    scroll_.set_min_content_height(350);
    scroll_.add(view_);
    view_.set_headers_visible(false);
    view_.set_activate_on_single_click(true);
    view_.set_hover_selection(true); // highlight the row under the pointer
    view_.set_enable_search(false);

    box_.set_border_width(6);
    box_.pack_start(entry_, Gtk::PACK_SHRINK);
    box_.pack_start(scroll_, Gtk::PACK_EXPAND_WIDGET);
    box_.show_all();
    popover_.add(box_);
    set_popover(popover_);

    entry_.signal_search_changed().connect(
        sigc::mem_fun(*this, &SearchableTreeCombo::onSearchChanged));
    entry_.signal_activate().connect(
        sigc::mem_fun(*this, &SearchableTreeCombo::onSearchActivated));
    view_.signal_row_activated().connect(
        sigc::mem_fun(*this, &SearchableTreeCombo::onRowActivated));
    popover_.signal_show().connect(
        sigc::mem_fun(*this, &SearchableTreeCombo::onPopoverShown));
}

void SearchableTreeCombo::setModel(
    const Glib::RefPtr<Gtk::TreeStore> &model,
    const Gtk::TreeModelColumn<Glib::ustring> &text_column)
{
    model_ = model;
    textColumn_ = &text_column;
    active_.reset();
    label_.set_text("");

    filter_ = Gtk::TreeModelFilter::create(model_);
    filter_->set_visible_func(
        sigc::mem_fun(*this, &SearchableTreeCombo::rowVisible));
    view_.set_model(filter_);
    view_.remove_all_columns();
    view_.append_column("", text_column);
}

void SearchableTreeCombo::setPreferredWidth(int minimum_width,
                                            int natural_width)
{
    minimumWidth_ = minimum_width;
    naturalWidth_ = natural_width;
}

void SearchableTreeCombo::get_preferred_width_vfunc(int &minimum_width,
                                                    int &natural_width) const
{
    minimum_width = std::max(minimumWidth_, 10);
    natural_width = std::max(naturalWidth_, minimum_width);
}

void SearchableTreeCombo::get_preferred_width_for_height_vfunc(
    int, int &minimum_width, int &natural_width) const
{
    get_preferred_width_vfunc(minimum_width, natural_width);
}

Gtk::TreeModel::iterator SearchableTreeCombo::get_active() const
{
    if (active_ && model_) {
        const auto path = active_->get_path();
        if (!path.empty()) {
            return model_->get_iter(path);
        }
    }
    return Gtk::TreeModel::iterator();
}

void SearchableTreeCombo::set_active(const Gtk::TreeModel::iterator &it)
{
    if (!it || !model_) {
        set_active(-1);
        return;
    }
    const auto path = model_->get_path(it);
    if (active_ && active_->get_path() == path) {
        return;
    }
    active_.reset(new Gtk::TreeRowReference(model_, path));
    label_.set_text((*it)[*textColumn_]);
    signal_changed_.emit();
}

void SearchableTreeCombo::set_active(int)
{
    if (!active_) {
        return;
    }
    active_.reset();
    label_.set_text("");
    signal_changed_.emit();
}

Glib::ustring
SearchableTreeCombo::rowText(const Gtk::TreeModel::const_iterator &it) const
{
    Glib::ustring ret = (*it)[*textColumn_];
    // a row is also matched against the text of its ancestors (e.g. the
    // make), so that "canon 50" finds a Canon lens whose own name omits the
    // make
    for (auto p = (*it).parent(); p; p = (*p).parent()) {
        ret = (*p)[*textColumn_] + " " + ret;
    }
    return ret.casefold();
}

bool SearchableTreeCombo::rowVisible(
    const Gtk::TreeModel::const_iterator &it) const
{
    return query_.empty() || anyVisible(it);
}

bool SearchableTreeCombo::anyVisible(
    const Gtk::TreeModel::const_iterator &it) const
{
    if (it->children().empty()) {
        return rowText(it).find(query_) != Glib::ustring::npos;
    }
    // parents are shown only if at least one descendant is
    for (auto child = it->children().begin(); child != it->children().end();
         ++child) {
        if (anyVisible(child)) {
            return true;
        }
    }
    return false;
}

void SearchableTreeCombo::onSearchChanged()
{
    query_ = entry_.get_text().casefold();
    filter_->refilter();
    if (query_.empty()) {
        view_.collapse_all();
    }
    revealActive();
}

void SearchableTreeCombo::onSearchActivated()
{
    // Enter selects the first visible leaf
    Gtk::TreeModel::const_iterator it = filter_->children().begin();
    while (it && !it->children().empty()) {
        it = it->children().begin();
    }
    if (it) {
        choose(filter_->get_path(it));
    }
}

void SearchableTreeCombo::onRowActivated(const Gtk::TreeModel::Path &path,
                                         Gtk::TreeViewColumn *)
{
    const auto it = filter_->get_iter(path);
    if (it && !it->children().empty()) {
        if (view_.row_expanded(path)) {
            view_.collapse_row(path);
        } else {
            view_.expand_row(path, false);
        }
    } else {
        choose(path);
    }
}

void SearchableTreeCombo::choose(const Gtk::TreeModel::Path &filter_path)
{
    const auto path = filter_->convert_path_to_child_path(filter_path);
    popover_.popdown();
    set_active(model_->get_iter(path));
}

void SearchableTreeCombo::onPopoverShown()
{
    if (entry_.get_text().empty()) {
        query_.clear();
        filter_->refilter();
        view_.collapse_all();
        revealActive();
    } else {
        entry_.set_text(""); // triggers onSearchChanged()
    }
    entry_.grab_focus();
}

void SearchableTreeCombo::revealActive()
{
    if (active_) {
        const auto path = active_->get_path();
        if (!path.empty()) {
            const auto fpath = filter_->convert_child_path_to_path(path);
            if (!fpath.empty()) {
                view_.expand_to_path(fpath);
                view_.get_selection()->select(fpath);
                view_.scroll_to_row(fpath, 0.5);
            }
        }
    }
}


} } // namespace art::gui
