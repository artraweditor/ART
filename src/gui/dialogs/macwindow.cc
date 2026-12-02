#include "macwindow.h"

#ifdef __APPLE__
#import <AppKit/AppKit.h>
extern "C" {
#include <gtk/gtk.h>
#include <gdk/quartz/gdkquartz-cocoa-access.h>
}

namespace art { namespace dialogs {

namespace {

void apply(GtkWindow *w)
{
    if (gtk_window_get_window_type(w) != GTK_WINDOW_TOPLEVEL ||
        !gtk_window_get_decorated(w)) {
        return; // menus, tooltips, undecorated popups: leave alone
    }
    GdkWindow *gw = gtk_widget_get_window(GTK_WIDGET(w));
    if (!gw) return;
    NSWindow *nw = gdk_quartz_window_get_nswindow(gw);
    if (!nw) return;
    nw.styleMask &= ~NSWindowStyleMaskFullSizeContentView;
    nw.titlebarAppearsTransparent = NO;
    nw.titleVisibility = NSWindowTitleVisible;
    nw.opaque = YES;
    nw.backgroundColor = [NSColor windowBackgroundColor];
}

gboolean onMap(GSignalInvocationHint *, guint n, const GValue *vals, gpointer)
{
    if (n > 0 && G_VALUE_HOLDS_OBJECT(&vals[0])) {
        gpointer o = g_value_get_object(&vals[0]);
        if (o && GTK_IS_WINDOW(o)) apply(GTK_WINDOW(o));
    }
    return TRUE; // keep the hook installed
}

} // namespace

void installNativeWindowFix()
{
    static bool done = false;
    if (done) return;
    done = true;
    // Emission hooks need the signal class to exist.
    g_type_class_ref(GTK_TYPE_WINDOW);
    g_signal_add_emission_hook(g_signal_lookup("map", GTK_TYPE_WIDGET), 0,
                               onMap, nullptr, nullptr);
}

}} // namespace art::dialogs

#else

namespace art { namespace dialogs {
void installNativeWindowFix() {}
}}

#endif
