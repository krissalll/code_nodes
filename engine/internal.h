#pragma once

#include "base.h"

// A lane includes the stroke and the clear strip separating it from the next stroke.
#define CODE_LANE_PITCH 1.5
#define CODE_TRACE_WIDTH (.624 * CODE_LANE_PITCH)
// Two opposing 45-degree arcs must fit a one-lane shift.
#define CODE_RADIUS 2.5
#define CODE_TANGENT (CODE_RADIUS * (M_SQRT2 - 1))
#define CODE_RAMP (3 * CODE_LANE_PITCH)
// Only the channel half of the placement grid grows. File sizes stay fixed.
#define CODE_PITCH (5 + 5 * CODE_LANE_PITCH)
// Full bends have a radius of two grid pitches where space permits.
#define CODE_SWEEP (2 * CODE_PITCH * (M_SQRT2 - 1))
#define CODE_PAIR_GAP (25 * CODE_LANE_PITCH)
#define CODE_LEAF_GAP (6 * CODE_LANE_PITCH)

typedef struct CodeFile CodeFile;

typedef struct {
  char* name;
  double x, y;
  int first, count;
} CodeFolder;

typedef struct {
  CodeFile* file;
  bool implementation;
} CodeLink;

struct CodeFile {
  char* path;
  const char* name;
  Array *imports, *users;
  CodeFolder* folder;
  CodeFile* program;
  int entry;
  double x, y, radius;
  bool busy;
};

typedef struct {
  double x, y;
  unsigned lanes;
  // Trim distances on the outgoing segment. A negative start lies inside a bend.
  float offset, start, finish;
  // The initial bridge height or a new height halfway along an open straight.
  unsigned height;
  // Total ports for a shared trunk and lane slots per 45-degree approach.
  uint8_t ports, slots;
  bool trunk;
} CodePoint;

typedef struct {
  double x, y, tx, ty, dx, dy, length;
} CodeLane;

typedef struct {
  int from, to, load;
  double length, span;
  unsigned start, count, widest;
  bool pair, joined, blocked;
} CodeTrace;

typedef struct {
  Matrix footprint;
  unsigned height;
} CodeShadow;

typedef struct {
  int count, links;
  bool incomplete;
  CodePoint* pads;
  double* radii;
  CodeTrace* traces;
  Array *points, *contacts, *shadows;
} CodeRoutes;

typedef struct {
  int count, links, entries, folders;
  CodeFolder* groups;
  CodeFile* files;
  CodeFile** order;
} CodeGraph;

/// Place related files together using Chalk’s placement rules.
/// Leave routing to the caller so dragging can skip placement.
void code_nodes_layout(CodeGraph* graph);
/// Return the bubble radius in map units before zoom and selection.
/// Use the same footprint for placement, routing and painting.
double code_nodes_radius(CodeFile* file);
/// Capture file positions and dependencies without retaining editor objects.
/// The snapshot can be routed on a worker thread.
CodeRoutes* code_nodes_routes_new(CodeGraph* graph);
/// Connect related files on an eight-direction grid.
/// Give each complete route its own ordered lane on every shared section.
void code_nodes_route(CodeRoutes* routes, bool dragging);
/// Append the bend from the previous lane, then return the next straight in lane.
/// Both the clearance check and the painter finish that straight at (tx, ty).
bool code_nodes_lane(Array* cr, CodeLane* lane, CodePoint p, CodePoint q);
