#pragma once

#include <stdbool.h>

// One WebAssembly instance per job. Only the worker sees linear memory.
#define IMPORT(name) __attribute__((import_name(name)))
#define EXPORT(name) __attribute__((export_name(name)))

/// Allocate one graph and a contiguous UTF-8 path buffer.
/// The worker copies the zero-terminated paths into the returned address.
EXPORT("begin") char* begin_graph(int count, unsigned bytes);
/// Register one file and its rank in the search order.
/// For a drag, restore its existing footprint instead of computing a layout.
EXPORT("file")
void add_file(int id, int rank, int entry, double x, double y, double radius, bool busy);
/// Connect one consumer to its provider.
/// Mark implementation pairs for tight placement and a wider contact.
EXPORT("link") void add_link(int consumer, int provider, bool pair);
/// Lay out the graph or reroute the supplied positions and emit the drawing.
/// Return true when the router could not connect all files.
EXPORT("run") bool run_graph(bool dragging);
/// Send a bubble and its unscaled radius to the renderer.
/// The order matches the input paths.
IMPORT("pad") void emit_pad(double x, double y, double radius, bool busy);
/// Identify the consecutive range of files belonging to a folder.
/// The label is a zero-terminated string in linear memory.
IMPORT("folder") void emit_folder(const char* label, int first, int count);
/// Start a trace from provider to consumer.
/// Geometry follows in reverse from the consuming end.
IMPORT("trace") void emit_trace(int from, int to, bool start_trunk, bool end_trunk);
/// Report a circular arc when replaying a routed lane for the webview.
/// The start angle and signed sweep are in radians.
IMPORT("arc") void emit_arc(double x, double y, double radius, double start, double sweep);
/// Append one trimmed straight after its incoming bends.
/// The trim lengths and elevation locate arrows and ramps.
IMPORT("lane")
void emit_lane(double x, double y, double tx, double ty, double start, double finish,
  unsigned lanes, unsigned height);
/// Report a close contact between two bubbles.
/// Implementation pairs have a broader neck.
IMPORT("contact") void emit_contact(int from, int to, bool pair);
/// Report the transform and elevation of a crossing shadow.
/// Matrix components follow Canvas transform order.
IMPORT("shadow")
void emit_shadow(double xx, double yx, double xy, double yy, double x, double y, unsigned height);
