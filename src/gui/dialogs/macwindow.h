#pragma once

namespace art { namespace dialogs {

// macOS only: from now on, every normal (decorated, non-popup) GtkWindow that
// gets mapped has its NSWindow made opaque with a standard titlebar. GDK
// quartz creates them non-opaque with a clear background, which macOS 27
// renders as a transparent titlebar. Call once after gtk_init().
// No-op elsewhere.
void installNativeWindowFix();

}} // namespace art::dialogs
