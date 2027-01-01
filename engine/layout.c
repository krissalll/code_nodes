#include "internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum { CELL_SIZE = 240, ENTRY_WEIGHT = 6, NEAR_LIMIT = 64 };

typedef struct {
  double dx, dy;
  int next, cx, cy;
} Motion;

static unsigned cell(int x, int y, int count) {
  unsigned hx = ( unsigned )x * 73856093u, hy = ( unsigned )y * 19349663u;
  return (hx ^ hy) % count;
}

static bool isolated(CodeFile* file) {
  return !file->imports->len && !file->users->len;
}

// Separate entry points that have dependency trees. Standalone tools can pack together.
static int weight(CodeFile* file) {
  return file->entry && !isolated(file) ? ENTRY_WEIGHT : 1;
}

static double spacing(CodeFile* a, CodeFile* b) {
  double size = a->radius + b->radius;
  if (a->folder != b->folder) return size + 68;
  if (a->program && b->program && a->program != b->program) return size + 106;
  bool alone_a = isolated(a), alone_b = isolated(b);
  if (alone_a && alone_b) return size + 14;
  if (alone_a || alone_b) return size + 54;
  if (a->entry && b->entry) return 185;
  if (a->entry && a->program) return size + 58;
  if (b->entry && b->program) return size + 58;
  return size + 25;
}

static void insert_pad(CodeGraph* graph, Motion* motion, int* grid, int i) {
  CodeFile* file = graph->files + i;
  int cx = floor(file->x / CELL_SIZE), cy = floor(file->y / CELL_SIZE);
  unsigned slot = cell(cx, cy, graph->count);
  motion[i].cx = cx;
  motion[i].cy = cy;
  motion[i].next = grid[slot];
  grid[slot] = i;
}

// Only compare nearby bubbles. This keeps repulsion local even in large repositories.
static void repel(CodeGraph* graph, Motion* motion, int* grid, int i, bool finish) {
  CodeFile* a = graph->files + i;
  int cx = floor(a->x / CELL_SIZE), cy = floor(a->y / CELL_SIZE);
  for (int x = cx - 1; x <= cx + 1; ++x) {
    for (int y = cy - 1; y <= cy + 1; ++y) {
      int head = grid[cell(x, y, graph->count)];
      for (int j = head; j >= 0; j = motion[j].next) {
        CodeFile* b = graph->files + j;
        if (motion[j].cx != x || motion[j].cy != y) continue;
        double dx = a->x - b->x, dy = a->y - b->y;
        if (!dx && !dy) dx = 1;
        double distance = sqrt(dx * dx + dy * dy + .01);
        double room = spacing(a, b) + (finish ? 0 : 14);
        if (distance > room + 20) continue;
        double push = MAX(0., room - distance) * .28 + 2;
        if (finish) push = MAX(0., room - distance) * .48;
        dx *= push / distance;
        dy *= push / distance;
        motion[i].dx += dx;
        motion[i].dy += dy;
        motion[j].dx -= dx;
        motion[j].dy -= dy;
      }
    }
  }
  insert_pad(graph, motion, grid, i);
}

typedef enum { ALL_LINKS, BETWEEN_FOLDERS, OUTSIDE_FOLDERS } Clearance;

// Walk a narrow strip along the entire link. A distant dependency can pass
// through an unrelated folder, well outside either endpoint's neighborhood.
static void clear_route(
  CodeGraph* graph, Motion* motion, int* grid, CodeFile* a, CodeFile* b, Clearance mode) {
  double dx = b->x - a->x, dy = b->y - a->y;
  double length = hypot(dx, dy);
  if (length < 40) return;
  dx /= length;
  dy /= length;
  const double margin = 48;
  int left = floor((MIN(a->x, b->x) - margin) / CELL_SIZE);
  int right = floor((MAX(a->x, b->x) + margin) / CELL_SIZE);
  int top = floor((MIN(a->y, b->y) - margin) / CELL_SIZE);
  int bottom = floor((MAX(a->y, b->y) + margin) / CELL_SIZE);
  for (int x = left; x <= right; ++x) {
    for (int y = top; y <= bottom; ++y) {
      double cx = (x + .5) * CELL_SIZE - a->x, cy = (y + .5) * CELL_SIZE - a->y;
      if (fabs(cy * dx - cx * dy) > CELL_SIZE * .71 + margin) continue;
      int head = grid[cell(x, y, graph->count)];
      for (int i = head; i >= 0; i = motion[i].next) {
        if (motion[i].cx != x || motion[i].cy != y) continue;
        CodeFile* item = graph->files + i;
        if (item == a || item == b) continue;
        double rx = item->x - a->x, ry = item->y - a->y;
        double side = ry * dx - rx * dy;
        double room = item->radius + 12 - fabs(side);
        if (room <= 0) continue;
        double part = (rx * dx + ry * dy) / length;
        if (part <= 0 || part >= 1) continue;
        bool foreign = item->folder != a->folder && item->folder != b->folder;
        if (mode == OUTSIDE_FOLDERS && !foreign) continue;
        // Steer unrelated files toward their group while links move. Once
        // the links settle, take the shortest way off the remaining lines.
        if (foreign && item->folder && mode != OUTSIDE_FOLDERS) {
          double cx = item->folder->x - a->x, cy = item->folder->y - a->y;
          side = cy * dx - cx * dy;
        }
        double force = foreign ? .52 : .18;
        if (mode != ALL_LINKS) force = .65;
        double push = copysign(room * force, side);
        motion[i].dx -= dy * push;
        motion[i].dy += dx * push;
        if (mode != ALL_LINKS || foreign) continue;
        Motion* start = motion + (a - graph->files);
        Motion* end = motion + (b - graph->files);
        start->dx += dy * push * (1 - part);
        start->dy -= dx * push * (1 - part);
        end->dx += dy * push * part;
        end->dy -= dx * push * part;
      }
    }
  }
}

static double side(CodeFile* a, CodeFile* b, CodeFile* c) {
  return (b->x - a->x) * (c->y - a->y) - (b->y - a->y) * (c->x - a->x);
}

static bool obstructs(CodeFile* a, CodeFile* b, CodeFile* c) {
  double dx = b->x - a->x, dy = b->y - a->y;
  double x = c->x - a->x, y = c->y - a->y;
  if (x * (x - dx) + y * (y - dy) >= 0) return false;
  double area = x * dy - y * dx, gap = c->radius + 8;
  return area * area < gap * gap * (dx * dx + dy * dy);
}

static CodeLink* link_at(CodeFile* file, unsigned i) {
  if (i < file->imports->len) return &at_index(file->imports, CodeLink, i);
  return &at_index(file->users, CodeLink, i - file->imports->len);
}

static CodeFile* adjacent(CodeFile* file, unsigned i) {
  return link_at(file, i)->file;
}

// Only the edges incident on a moved file can gain or lose crossings.
static double placement(
  CodeFile* a, CodeFile** near, int count, bool* crossed, bool require_spacing) {
  double score = 0;
  for (int i = 0; i < count; ++i) {
    CodeFile* other = near[i];
    if (other == a) continue;
    double gap = spacing(a, other);
    double dx = other->x - a->x, dy = other->y - a->y;
    if (dx * dx + dy * dy >= gap * gap) continue;
    // A swap can borrow some padding from a crowded spot. The settling
    // passes restore spacing, but the circles must always fit.
    if (require_spacing) return DBL_MAX;
    double distance = sqrt(dx * dx + dy * dy);
    if (distance < a->radius + other->radius) return DBL_MAX;
    score += 3 * (gap - distance);
  }
  for (int i = 0; i < count; ++i) {
    CodeFile* c = near[i];
    if (c == a) continue;
    for (unsigned k = 0; k < c->imports->len; ++k) {
      CodeFile* d = at_index(c->imports, CodeLink, k).file;
      if (d != a && obstructs(c, d, a)) score += 220;
    }
  }
  for (unsigned j = 0; j < a->imports->len + a->users->len; ++j) {
    CodeFile* b = adjacent(a, j);
    double length = hypot(b->x - a->x, b->y - a->y);
    score += length * (a->folder == b->folder ? 1 : .35);
    for (int i = 0; i < count; ++i) {
      CodeFile* c = near[i];
      if (c == a || c == b) continue;
      double offset = side(a, b, c);
      if (obstructs(a, b, c)) score += 220;
      for (unsigned k = 0; k < c->imports->len; ++k) {
        CodeFile* d = at_index(c->imports, CodeLink, k).file;
        if (d == b || d == a || offset * side(a, b, d) >= 0) continue;
        if (side(c, d, a) * side(c, d, b) >= 0) continue;
        score += 160;
        if (!crossed) continue;
        crossed[i] = true;
        for (int l = 0; l < count; ++l) {
          if (near[l] == d) crossed[l] = true;
        }
      }
    }
  }
  return score;
}

typedef enum { UNTANGLE, ALIGN, DOCK } Neighborhood;

static int nearby(
  CodeGraph* graph, Motion* motion, int* grid, int i, CodeFile** near, Neighborhood mode) {
  CodeFile* file = graph->files + i;
  unsigned degree = file->imports->len + file->users->len;
  if (!degree || (mode == UNTANGLE && degree > 12)) return 0;
  int count = 0;
  unsigned links = 0, ends = degree;
  int cx = motion[i].cx, cy = motion[i].cy;
  for (int x = cx - 1; x <= cx + 1; ++x) {
    for (int y = cy - 1; y <= cy + 1; ++y) {
      int head = grid[cell(x, y, graph->count)];
      for (int j = head; j >= 0; j = motion[j].next) {
        if (j == i || motion[j].cx != x || motion[j].cy != y) continue;
        CodeFile* other = graph->files + j;
        double dx = other->x - file->x, dy = other->y - file->y;
        if (dx * dx + dy * dy > CELL_SIZE * CELL_SIZE) continue;
        links += other->imports->len;
        if (mode == ALIGN) {
          ends += other->imports->len + other->users->len;
          if (ends > 72) file->busy = true;
        } else if (mode == UNTANGLE && links * degree > 1200) {
          return 0;
        }
        if (count == NEAR_LIMIT) return mode == DOCK ? -1 : 0;
        near[count++] = other;
      }
    }
  }
  return count;
}

static void exchange(CodeFile* a, CodeFile* b) {
  double x = a->x, y = a->y;
  a->x = b->x;
  a->y = b->y;
  b->x = x;
  b->y = y;
}

// A good route may require trading two occupied positions. Compare the
// changes to both files' links before committing either move.
static double swap_cost(CodeFile* a, CodeFile* b, CodeFile** near, int count) {
  double before = placement(b, near, count, NULL, false);
  if (before == DBL_MAX) return DBL_MAX;
  exchange(a, b);
  double cost = placement(a, near, count, NULL, false);
  if (cost != DBL_MAX) cost += (placement(b, near, count, NULL, false) - before);
  exchange(a, b);
  return cost;
}

// Try progressively smaller moves in the existing spatial grid. Keep the work
// bounded in dense neighborhoods and leave the final spacing pass to repel().
static void untangle(CodeGraph* graph, Motion* motion, int* grid, double step) {
  for (int i = 0; i < graph->count; ++i) {
    CodeFile* near[NEAR_LIMIT + 1];
    int count = nearby(graph, motion, grid, i, near, UNTANGLE);
    if (!count) continue;
    CodeFile* file = graph->files + i;
    double x = file->x, y = file->y;
    bool crossed[NEAR_LIMIT] = {0};
    bool try_swaps = step > 22;
    double best = placement(file, near, count, try_swaps ? crossed : NULL, !try_swaps);
    if (best == DBL_MAX) continue;
    double bx = x, by = y;
    for (int k = 0; k < 8; ++k) {
      file->x = x + step * cos(k * M_PI / 4);
      file->y = y + step * sin(k * M_PI / 4);
      double score = placement(file, near, count, NULL, true);
      if (score >= best) continue;
      best = score;
      bx = file->x;
      by = file->y;
    }
    file->x = x;
    file->y = y;
    CodeFile* partner = NULL;
    if (try_swaps) {
      near[count] = file;
      for (int j = 0; j < count; ++j) {
        if (!crossed[j]) continue;
        CodeFile* other = near[j];
        if (other->folder != file->folder || other->program != file->program) continue;
        if (other->imports->len + other->users->len > 12) continue;
        if (hypot(other->x - x, other->y - y) > CELL_SIZE / 2) continue;
        double score = swap_cost(file, other, near, count + 1);
        if (score >= best) continue;
        best = score;
        partner = other;
      }
    }
    if (partner) {
      exchange(file, partner);
    } else {
      file->x = bx;
      file->y = by;
    }
  }
}

typedef struct {
  double x, y, pull;
} Anchor;

typedef struct {
  CodeFile* files;
  int count, weight, connected;
  Array* links;
  double x, y, radius;
  bool placed;
  size_t depth;
} Branch;

// Index paths are sorted. Each contiguous range with a common prefix is a subtree.
static int branches(Branch parent, Branch* parts) {
  CodeFile* files = parent.files;
  int count = 0;
  for (int i = 0; i < parent.count;) {
    Branch* part = parts + count++;
    part->files = files + i;
    const char* path = files[i].path;
    const char* slash = strchr(path + parent.depth, '/');
    if (slash) part->depth = slash - path + 1;
    while (true) {
      part->weight += weight(files + i);
      ++part->count;
      ++i;
      if (!slash || i == parent.count) break;
      if (strncmp(files[i].path, path, part->depth)) break;
    }
  }
  return count;
}

static void group_folders(CodeGraph* graph, Branch* parts, int n) {
  int dirs = 0;
  for (int i = 0; i < n; ++i) {
    if (parts[i].depth && parts[i].count > 1) ++dirs;
  }
  if (dirs < 2 || graph->entries < 2) return;
  graph->groups = ZERO(CodeFolder, n);
  for (int i = 0; i < n; ++i) {
    Branch* part = parts + i;
    if (!part->depth) continue;
    CodeFolder* folder = graph->groups + graph->folders++;
    folder->first = part->files - graph->files;
    folder->count = part->count;
    const char* end = part->files->path + part->depth - 1;
    const char* start = end;
    while (start > part->files->path && start[-1] != '/') --start;
    folder->name = strndup(start, end - start);
    for (int j = 0; j < part->count; ++j) part->files[j].folder = folder;
  }
}

// Directories with their own connected entry points form separate programs,
// even when both programs include many of the same headers.
static bool group_programs(Branch* parts, int n) {
  int programs = 0;
  for (int i = 0; i < n; ++i) {
    if (parts[i].weight > parts[i].count) ++programs;
  }
  if (programs < 2) return false;
  // Sibling executables can share their directory's headers. Only a
  // nested directory with an entry point needs a separate footprint.
  bool separate = false;
  for (int i = 0; i < n; ++i) {
    Branch* part = parts + i;
    if (!part->depth || part->weight == part->count) continue;
    separate = true;
    for (int j = 0; j < part->count; ++j) part->files[j].program = part->files;
  }
  return separate;
}

typedef struct {
  CodeFile *inside, *outside;
  int peer;
} Span;

// Account for a link in the directory where its endpoints first diverge.
// Keep both file offsets, since a connection rarely lands at a folder's center.
static void connect_branches(Branch parent, Branch* parts, int n) {
  AUTO_FREE int* owner = ALLOC(int, parent.count);
  int index = 0;
  for (int i = 0; i < n; ++i) {
    parts[i].links = array_new(sizeof(Span), 0);
    for (int j = 0; j < parts[i].count; ++j) owner[index++] = i;
  }
  for (int i = 0; i < parent.count; ++i) {
    CodeFile* file = parent.files + i;
    for (unsigned j = 0; j < file->imports->len; ++j) {
      CodeFile* target = at_index(file->imports, CodeLink, j).file;
      if (target < parent.files || target >= parent.files + parent.count) continue;
      int a = owner[i], b = owner[target - parent.files];
      if (a == b) continue;
      Span out = {file, target, b}, in = {target, file, a};
      append(parts[a].links, out);
      append(parts[b].links, in);
    }
  }
}

static double link_length(Branch* parts, Branch* part, double x, double y, double angle) {
  double c = cos(angle), s = sin(angle), sum = 0;
  for (unsigned j = 0; j < part->links->len; ++j) {
    Span span = at_index(part->links, Span, j);
    Branch* peer = parts + span.peer;
    if (!peer->placed) continue;
    double dx = x - peer->x, dy = y - peer->y;
    if (part->placed) {
      dx += span.inside->x * c - span.inside->y * s - span.outside->x;
      dy += span.inside->x * s + span.inside->y * c - span.outside->y;
    }
    sum += sqrt(dx * dx + dy * dy);
  }
  return sum;
}

static double cost(Branch* parts, int n, Branch* part, double x, double y) {
  double score = .055 * hypot(x, y * 1.45);
  for (int j = 0; j < n; ++j) {
    Branch* other = parts + j;
    if (!other->placed || part == other) continue;
    double gap = part->radius + other->radius;
    double dx = x - other->x, dy = y - other->y;
    double d2 = dx * dx + dy * dy;
    if (d2 < gap * gap - .01) return DBL_MAX;
    score += 10 * gap * gap / d2;
  }
  return score + link_length(parts, part, x, y, 0);
}

// Test the free positions around each neighboring disk, then turn the subtree
// toward the files it connects to. A rigid turn preserves all internal distances.
static void pack_branch(Branch* parts, int n, Branch* part) {
  double best = DBL_MAX;
  if (part->placed) best = cost(parts, n, part, part->x, part->y);
  for (int j = 0; j < n; ++j) {
    Branch* other = parts + j;
    if (!other->placed || part == other) continue;
    double gap = part->radius + other->radius;
    for (int k = 0; k < 24; ++k) {
      double angle = k * M_PI / 12;
      double x = other->x + gap * cos(angle);
      double y = other->y + gap * sin(angle);
      double score = cost(parts, n, part, x, y);
      if (score >= best) continue;
      best = score;
      part->x = x;
      part->y = y;
    }
  }
  part->placed = true;
  if (part->count < 2 || !part->links->len) return;
  best = DBL_MAX;
  double turn = 0;
  for (int k = 0; k < 32; ++k) {
    double angle = M_PI * k / 16;
    double sum = link_length(parts, part, part->x, part->y, angle);
    if (sum >= best) continue;
    best = sum;
    turn = angle;
  }
  double c = cos(turn), s = sin(turn);
  for (int i = 0; i < part->count; ++i) {
    CodeFile* file = part->files + i;
    double x = file->x, y = file->y;
    file->x = x * c - y * s;
    file->y = x * s + y * c;
  }
}

// A full contact search is cubic in sibling count. In very wide directories
// walk the links into adjacent spiral slots, then relax the same file springs.
static void pack_wide(Branch parent, Branch* parts, int n) {
  AUTO_FREE int* stack = ALLOC(int, n);
  double spacing = 52 * sqrt(( double )parent.weight / n);
  int slot = 0;
  for (int i = 0; i < n; ++i) {
    if (parts[i].placed) continue;
    int count = 0;
    stack[count++] = i;
    parts[i].placed = true;
    while (count) {
      Branch* part = parts + stack[--count];
      double angle = 2 * sqrt(M_PI * slot);
      double distance = spacing * sqrt(slot);
      ++slot;
      part->x = cos(angle) * distance;
      part->y = sin(angle) * distance;
      for (unsigned j = 0; j < part->links->len; ++j) {
        int peer = at_index(part->links, Span, j).peer;
        if (parts[peer].placed) continue;
        parts[peer].placed = true;
        stack[count++] = peer;
      }
    }
  }
}

static void pack_groups(Branch* parts, int n) {
  for (int step = 0; step < n; ++step) {
    Branch* next = NULL;
    for (int i = 0; i < n; ++i) {
      Branch* part = parts + i;
      if (part->placed) continue;
      if (next && part->connected < next->connected) continue;
      bool tied = next && part->connected == next->connected;
      if (tied && part->links->len <= next->links->len) continue;
      next = part;
    }
    pack_branch(parts, n, next);
    for (unsigned j = 0; j < next->links->len; ++j) {
      int peer = at_index(next->links, Span, j).peer;
      ++parts[peer].connected;
    }
  }
  // Revisit each choice with all endpoints available. Only accept improvements.
  for (int pass = 0; pass < 2; ++pass) {
    for (int i = 0; i < n; ++i) pack_branch(parts, n, parts + i);
  }
}

static void place(Branch parent, CodeGraph* root) {
  if (parent.count == 1) return;
  AUTO_FREE Branch* parts = ZERO(Branch, parent.count);
  int n = branches(parent, parts);
  if (n == 1) return place(*parts, root);
  if (root) group_folders(root, parts, n);
  bool separate = (!root || !root->folders) && group_programs(parts, n);
  for (int i = 0; i < n; ++i) {
    Branch* part = parts + i;
    if (part->depth) place(*part, NULL);
    part->radius = (root ? 41 : 48) * sqrt(part->weight);
    if (root && part->files->folder) part->radius += 28;
  }
  connect_branches(parent, parts, n);
  if (n > 64) {
    pack_wide(parent, parts, n);
  } else {
    pack_groups(parts, n);
  }
  for (int i = 0; i < n; ++i) {
    Branch* part = parts + i;
    array_free(part->links);
    CodeFolder* folder = root ? part->files->folder : NULL;
    if (folder) folder->x = part->x;
    if (folder) folder->y = part->y;
    for (int j = 0; j < part->count; ++j) {
      part->files[j].x += part->x;
      part->files[j].y += part->y;
    }
  }
  if (root) return;
  // Normalize this directory to its reserved disk before placing it in its parent.
  double x1 = DBL_MAX, y1 = DBL_MAX, x2 = -DBL_MAX, y2 = -DBL_MAX;
  for (int i = 0; i < n; ++i) {
    Branch* part = parts + i;
    x1 = MIN(x1, part->x - part->radius);
    x2 = MAX(x2, part->x + part->radius);
    y1 = MIN(y1, part->y - part->radius);
    y2 = MAX(y2, part->y + part->radius);
  }
  double dx = x2 - x1, dy = y2 - y1;
  double stretch = pow(CLAMP(dy / dx, .25, 4.), .32);
  double radius = 0;
  for (int i = 0; i < parent.count; ++i) {
    CodeFile* file = parent.files + i;
    file->x = (file->x - .5 * (x1 + x2)) * stretch;
    file->y = (file->y - .5 * (y1 + y2)) / stretch;
    radius = MAX(radius, hypot(file->x, file->y));
  }
  double factor = 48 * (sqrt(parent.weight) - .8) / MAX(1., radius);
  for (int i = 0; i < n; ++i) {
    Branch* part = parts + i;
    double x = part->x - .5 * (x1 + x2);
    double y = part->y - .5 * (y1 + y2);
    double offset = 0;
    if (separate && part->weight > part->count) offset = 65 / MAX(1., hypot(x, y));
    for (int j = 0; j < part->count; ++j) {
      CodeFile* file = part->files + j;
      file->x = file->x * factor + x * offset;
      file->y = file->y * factor + y * offset;
    }
  }
}

static void seed(CodeGraph* graph) {
  Branch root = {.files = graph->files, .count = graph->count};
  for (int i = 0; i < root.count; ++i) root.weight += weight(root.files + i);
  place(root, graph);
  if (graph->entries == 1) {
    CodeFile* main = graph->order[0];
    main->x = main->y = 0;
  }
}

// Refine a settled region without disturbing its boundary. Keep long links as
// obstacles even when neither endpoint belongs to the region.
enum {
  TRAVEL = 180,
  REACH = CELL_SIZE + TRAVEL,
  ROUTE_MARGIN = REACH + 60,
  NODE_MARGIN = REACH + 220
};

typedef struct {
  CodeFile *a, *b;
} Segment;

typedef struct {
  CodeFile* file;
  double x, y, best_x, best_y;
} Move;

typedef struct {
  CodeFile** files;
  Segment* edges;
  Move* moves;
  int count, links, movable, budget;
} Region;

static bool crosses(CodeFile* a, CodeFile* b, CodeFile* c, CodeFile* d) {
  if (MAX(a->x, b->x) <= MIN(c->x, d->x)) return false;
  if (MAX(c->x, d->x) <= MIN(a->x, b->x)) return false;
  if (MAX(a->y, b->y) <= MIN(c->y, d->y)) return false;
  if (MAX(c->y, d->y) <= MIN(a->y, b->y)) return false;
  bool straddles = side(a, b, c) * side(a, b, d) < 0;
  return straddles && side(c, d, a) * side(c, d, b) < 0;
}

typedef struct {
  double cost;
  int crossings, obstacles, crowded;
} Score;

static double link_penalty(CodeFile* a, CodeFile* b, CodeFile* c, Score* score) {
  if (a == c || b == c || !obstructs(a, b, c)) return 0;
  if (c->folder != a->folder && c->folder != b->folder) return DBL_MAX;
  double gap = c->radius + 8 - fabs(side(a, b, c)) / hypot(a->x - b->x, a->y - b->y);
  if (gap > 5) ++score->obstacles;
  return 3 * gap * gap;
}

// Only the moving file and its incident links can change the score.
// Continuous clearance penalties let adjacent files make room for each other.
static Score energy(Region* area, CodeFile* a) {
  Score score = {0};
  for (int i = 0; i < area->count; ++i) {
    CodeFile* c = area->files[i];
    if (c == a) continue;
    double gap = spacing(a, c);
    double dx = a->x - c->x, dy = a->y - c->y;
    double distance2 = dx * dx + dy * dy;
    if (distance2 >= gap * gap) continue;
    double shortfall = gap - sqrt(distance2);
    double limit = a->folder != c->folder ? 12 : 34;
    if (shortfall > limit) return (Score){.cost = DBL_MAX};
    if (shortfall > 16) ++score.crowded;
    score.cost += shortfall * shortfall;
  }
  for (int i = 0; i < area->links; ++i) {
    Segment s = area->edges[i];
    score.cost += link_penalty(s.a, s.b, a, &score);
  }
  for (unsigned j = 0; j < a->imports->len + a->users->len; ++j) {
    CodeFile* b = adjacent(a, j);
    score.cost += hypot(a->x - b->x, a->y - b->y);
    for (int i = 0; i < area->count; ++i) {
      CodeFile* c = area->files[i];
      score.cost += link_penalty(a, b, c, &score);
    }
    for (int i = 0; i < area->links; ++i) {
      Segment s = area->edges[i];
      if (crosses(a, b, s.a, s.b)) ++score.crossings;
    }
  }
  score.cost += 1200 * score.crossings;
  return score;
}

// Simulated annealing can cross a temporary barrier that traps single moves
// and pair swaps. For dense regions use a short greedy pass instead.
static void optimize(Region* area, int budget) {
  if (!area->movable) return;
  int n = area->movable;
  Score total = {0}, best = {0};
  int size = area->count + area->links;
  int trials = MIN(n * budget, 160000000 / size / size);
  bool greedy = trials < n * 250;
  if (greedy) trials = MIN(trials, 32 * n);
  if (trials < n * 4) return;
  bool tangled = false;
  for (int i = 0; i < n; ++i) {
    Score score = energy(area, area->moves[i].file);
    if (!score.crossings && !score.obstacles) continue;
    tangled = true;
    break;
  }
  if (!tangled) return;
  // Repeat scans of the same graph must give the same result.
  Random rng;
  seed_random(&rng, n);
  for (int k = 0; k < trials; ++k) {
    Move* move = area->moves + pick(&rng, n);
    CodeFile* file = move->file;
    double x = file->x, y = file->y;
    double t = 1 - ( double )k / trials;
    double angle = fraction(&rng) * 2 * M_PI;
    double radius = fraction(&rng) * (70 * t + 7);
    // Alternate small displacements with a jump around a direct neighbor.
    if (k % 3 == 0) {
      unsigned degree = file->imports->len + file->users->len;
      CodeFile* pivot = adjacent(file, pick(&rng, degree));
      file->x = pivot->x;
      file->y = pivot->y;
      radius = spacing(file, pivot) + 10 * fraction(&rng);
    }
    file->x += cos(angle) * radius;
    file->y += sin(angle) * radius;
    double tx = file->x, ty = file->y;
    Score after = {.cost = DBL_MAX};
    if (hypot(tx - move->x, ty - move->y) <= TRAVEL) after = energy(area, file);
    file->x = x;
    file->y = y;
    if (after.cost >= DBL_MAX) continue;
    Score before = energy(area, file);
    if (before.cost >= DBL_MAX) continue;
    double change = after.cost - before.cost;
    if (greedy) {
      if (after.crossings > before.crossings || after.obstacles > before.obstacles) continue;
      if (after.crowded > before.crowded || change >= 0) continue;
    } else if (change > 0 && fraction(&rng) >= exp(-change / (450 * t * t))) {
      continue;
    }
    file->x = tx;
    file->y = ty;
    total.cost += change;
    total.crossings += after.crossings - before.crossings;
    total.crowded += after.crowded - before.crowded;
    total.obstacles += after.obstacles - before.obstacles;
    // Totals are deltas from the original layout. Never trade a crossing
    // for an extra obstruction or an overlap in the saved result.
    if (total.crowded > 0 || total.obstacles > 0 || total.crossings > best.crossings) continue;
    if (total.crossings == best.crossings && total.cost >= best.cost) continue;
    best = total;
    for (int j = 0; j < n; ++j) {
      Move* m = area->moves + j;
      m->best_x = m->file->x;
      m->best_y = m->file->y;
    }
  }
  for (int i = 0; i < n; ++i) {
    Move* move = area->moves + i;
    move->file->x = move->best_x;
    move->file->y = move->best_y;
  }
}

enum { UNUSED, PENDING, SETTLED };

// Follow actual links so disconnected tools stay where the spring layout put
// them. The file buffer doubles as the queue until the center is known.
static void region_center(
  CodeGraph* graph, int index, uint8_t* state, CodeFile** files, double* cx, double* cy) {
  CodeFile* seed = graph->files + index;
  double x = 0, y = 0;
  int members = 1;
  files[0] = seed;
  state[index] = PENDING;
  for (int j = 0; j < members; ++j) {
    CodeFile* a = files[j];
    x += a->x;
    y += a->y;
    for (unsigned k = 0; k < a->imports->len + a->users->len; ++k) {
      CodeFile* b = adjacent(a, k);
      if (state[b - graph->files] || b->folder != seed->folder) continue;
      if (fabs(b->x - seed->x) > REACH || fabs(b->y - seed->y) > REACH) continue;
      state[b - graph->files] = PENDING;
      files[members++] = b;
    }
  }
  *cx = CLAMP(x / members, seed->x - CELL_SIZE, seed->x + CELL_SIZE);
  *cy = CLAMP(y / members, seed->y - CELL_SIZE, seed->y + CELL_SIZE);
}

static bool local_links(CodeFile* file, double x, double y) {
  unsigned degree = file->imports->len + file->users->len;
  if (!degree || degree > 12) return false;
  for (unsigned k = 0; k < degree; ++k) {
    CodeFile* b = adjacent(file, k);
    if (b->folder != file->folder) return false;
    if (fabs(b->x - x) > REACH || fabs(b->y - y) > REACH) return false;
  }
  return true;
}

static void refine(CodeGraph* graph) {
  if (!graph->links) return;
  AUTO_FREE CodeFile** files = ALLOC(CodeFile*, graph->count);
  AUTO_FREE Segment* links = ALLOC(Segment, graph->links);
  AUTO_FREE Move* moves = ALLOC(Move, graph->count);
  AUTO_FREE uint8_t* state = ZERO(uint8_t, graph->count);
  int budget = MIN(1400, 1000000 / graph->count);
  for (int i = 0; i < graph->count; ++i) {
    if (state[i] || isolated(graph->files + i)) continue;
    double x, y;
    region_center(graph, i, state, files, &x, &y);
    Region area = {.files = files, .edges = links, .moves = moves};
    for (int j = 0; j < graph->count; ++j) {
      CodeFile* a = graph->files + j;
      double dx = a->x - x, dy = a->y - y;
      if (fabs(dx) <= NODE_MARGIN && fabs(dy) <= NODE_MARGIN) files[area.count++] = a;
      // Clip against both coordinate axes and the segment's normal.
      for (unsigned k = 0; k < a->imports->len; ++k) {
        CodeFile* b = adjacent(a, k);
        double tx = b->x - x, ty = b->y - y;
        if (MAX(tx, dx) < -ROUTE_MARGIN || MIN(tx, dx) > ROUTE_MARGIN) continue;
        if (MAX(ty, dy) < -ROUTE_MARGIN || MIN(ty, dy) > ROUTE_MARGIN) continue;
        double reach = ROUTE_MARGIN * (fabs(dx - tx) + fabs(dy - ty));
        if (fabs(dx * ty - dy * tx) > reach) continue;
        links[area.links++] = (Segment){a, b};
      }
      if (state[j] != PENDING) continue;
      bool outside = fabs(dx) > CELL_SIZE || fabs(dy) > CELL_SIZE;
      state[j] = outside ? UNUSED : SETTLED;
      if (outside) continue;
      if (local_links(a, x, y)) moves[area.movable++] = (Move){a, a->x, a->y, a->x, a->y};
    }
    optimize(&area, budget);
  }
}

static int directory_order(CodeFile* a, CodeFile* b) {
  size_t u = a->name - a->path, v = b->name - b->path;
  int order = strncmp(a->path, b->path, MIN(u, v));
  if (order) return order;
  return (u > v) - (u < v);
}

// A nearby dependency is useful as a placement hint. A long reference to
// a shared library should not pull siblings out of their directory.
static double affinity(CodeFile* a, CodeFile* b) {
  if (a->folder != b->folder || a->program != b->program) return .45;
  return directory_order(a, b) ? 1 : 1.8;
}

// The dense parts rarely have empty space for a single-file move. Optimize
// the assignment to existing slots instead. Penalize both total track length
// and very long connections, with a tether back to the directory layout.
static double wire_length(Move* move) {
  CodeFile* file = move->file;
  double cost = .45 * hypot(file->x - move->x, file->y - move->y);
  for (unsigned i = 0; i < file->imports->len + file->users->len; ++i) {
    CodeFile* peer = adjacent(file, i);
    double x = fabs(peer->x - file->x), y = fabs(peer->y - file->y);
    double length = MAX(x, y) + .414 * MIN(x, y);
    if (link_at(file, i)->implementation) cost += 3 * length;
    cost += length * affinity(file, peer) + length * length / 3200;
  }
  return cost;
}

// Count crossings of the links that move. An intersection between
// the two sets of links contributes half its cost on each side.
static double crossings(Region* area, CodeFile* file, CodeFile* other) {
  double count = 0;
  for (unsigned j = 0; j < file->imports->len + file->users->len; ++j) {
    CodeFile* peer = adjacent(file, j);
    if (peer == other) continue;
    for (int k = 0; k < area->links; ++k) {
      Segment s = area->edges[k];
      if (!crosses(file, peer, s.a, s.b)) continue;
      count += s.a == other || s.b == other ? .5 : 1;
    }
  }
  return count;
}

static double slot_score(Region* area, Move* a, Move* b) {
  double count = crossings(area, a->file, b->file) + crossings(area, b->file, a->file);
  return wire_length(a) + wire_length(b) + 260 * count;
}

// The shortest layout can strand files on opposite sides of their users.
// Try exchanges near each file's original slot, scoring the whole folder.
static void untwist(Region* area, Move* moves, int n, int budget) {
  int visits = budget * 2;
  for (int pass = 0; pass < 5; ++pass) {
    bool improved = false;
    for (int i = 0; i < n; ++i) {
      CodeFile* a = moves[i].file;
      for (int j = i + 1; j < n; ++j) {
        CodeFile* b = moves[j].file;
        if (--visits < 0) return;
        if (a->program != b->program || fabs(a->radius - b->radius) > 8) continue;
        if (hypot(a->x - b->x, a->y - b->y) > 530) continue;
        if (hypot(a->x - moves[j].x, a->y - moves[j].y) > 400) continue;
        if (hypot(b->x - moves[i].x, b->y - moves[i].y) > 400) continue;
        budget -= a->imports->len + a->users->len + b->imports->len + b->users->len;
        if (budget < 0) return;
        double before = slot_score(area, moves + i, moves + j);
        exchange(a, b);
        if (slot_score(area, moves + i, moves + j) >= before) {
          exchange(a, b);
        } else {
          improved = true;
        }
      }
    }
    if (!improved) break;
  }
}

static void assign_slots(CodeGraph* graph, Segment* edges) {
  AUTO_FREE Move* moves = ALLOC(Move, graph->count);
  AUTO_FREE double* room = ALLOC(double, graph->count);
  Random rng;
  seed_random(&rng, graph->count);
  for (int first = 0; first < graph->count;) {
    CodeFile* group = graph->files + first;
    int n = 0;
    while (first < graph->count && graph->files[first].folder == group->folder) {
      CodeFile* file = graph->files + first++;
      if (!file->busy || file->entry || isolated(file)) continue;
      room[n] = file->radius + 8;
      moves[n++] = (Move){file, file->x, file->y, file->x, file->y};
    }
    if (n < 2) continue;
    // Include links entering the folder, counting each internal edge once.
    Region area = {.edges = edges};
    for (CodeFile* a = group; a < graph->files + first; ++a) {
      for (unsigned j = 0; j < a->imports->len; ++j) {
        edges[area.links++] = (Segment){a, adjacent(a, j)};
      }
      for (unsigned j = 0; j < a->users->len; ++j) {
        CodeFile* b = at_index(a->users, CodeLink, j).file;
        if (b->folder != a->folder) edges[area.links++] = (Segment){b, a};
      }
    }
    int trials = n * MIN(900, 1200000 / graph->count);
    double score = 0, best = 0;
    for (int k = 0; k < trials; ++k) {
      int i = pick(&rng, n), j = pick(&rng, n);
      CodeFile *a = moves[i].file, *b = moves[j].file;
      if (i == j || a->program != b->program) continue;
      if (a->radius > room[j] || b->radius > room[i]) continue;
      if (hypot(a->x - moves[j].x, a->y - moves[j].y) > 400) continue;
      if (hypot(b->x - moves[i].x, b->y - moves[i].y) > 400) continue;
      double before = wire_length(moves + i) + wire_length(moves + j);
      exchange(a, b);
      double change = wire_length(moves + i) + wire_length(moves + j) - before;
      double t = 1 - ( double )k / trials;
      bool reject = change > 0 && fraction(&rng) >= exp(-change / (200 * t * t));
      if (reject) exchange(a, b);
      if (reject) continue;
      double temp = room[i];
      room[i] = room[j];
      room[j] = temp;
      score += change;
      if (score >= best) continue;
      best = score;
      for (int m = 0; m < n; ++m) {
        moves[m].best_x = moves[m].file->x;
        moves[m].best_y = moves[m].file->y;
      }
    }
    for (int m = 0; m < n; ++m) {
      moves[m].file->x = moves[m].best_x;
      moves[m].file->y = moves[m].best_y;
    }
    // Bound the number of segment comparisons even on very large graphs.
    untwist(&area, moves, n, 120000000 / graph->links);
  }
}

// Tighten long local links after separating the programs. External
// dependencies no longer compete with nearby files for these positions.
static void tighten(CodeGraph* graph, Motion* motion, int* grid) {
  int n = graph->count;
  int passes = CLAMP(45000 / n, 6, 64);
  for (int pass = 0; pass < passes; ++pass) {
    memset(grid, -1, sizeof(int) * n);
    memset(motion, 0, sizeof(Motion) * n);
    for (int i = 0; i < n; ++i) repel(graph, motion, grid, i, true);
    bool active = false;
    for (int i = 0; i < n; ++i) {
      CodeFile* a = graph->files + i;
      if (!a->program || pass >= passes - 4) continue;
      if (!pass) {
        CodeFile* near[NEAR_LIMIT];
        nearby(graph, motion, grid, i, near, ALIGN);
      }
      if (a->busy) continue;
      for (unsigned j = 0; j < a->imports->len; ++j) {
        CodeFile* b = adjacent(a, j);
        if (b->program != a->program) continue;
        double dx = b->x - a->x, dy = b->y - a->y;
        double length = hypot(dx, dy), rest = spacing(a, b) + 10;
        if (length <= rest) continue;
        double pull = MIN(9., (length - rest) * .12) / length;
        Motion* other = motion + (b - graph->files);
        motion[i].dx += dx * pull;
        motion[i].dy += dy * pull;
        other->dx -= dx * pull;
        other->dy -= dy * pull;
      }
    }
    for (int i = 0; i < n; ++i) {
      CodeFile* file = graph->files + i;
      if (!file->program || file->busy) continue;
      active = true;
      double speed = hypot(motion[i].dx, motion[i].dy);
      double gain = MIN(.7, 9. / MAX(.01, speed));
      file->x += gain * motion[i].dx;
      file->y += gain * motion[i].dy;
    }
    if (!active) break;
  }
}

// Reserve channels between pads, then favor short runs on a shared row,
// column or diagonal. Keep each file close to its untangled position.
static void align_pads(CodeGraph* graph, Motion* motion, int* grid) {
  const double step = 8;
  memset(grid, -1, sizeof(int) * graph->count);
  for (int i = 0; i < graph->count; ++i) {
    CodeFile* file = graph->files + i;
    file->busy = false;
    file->x = round(file->x / step) * step;
    file->y = round(file->y / step) * step;
    repel(graph, motion, grid, i, true);
  }
  for (int i = graph->count - 1; i >= 0; --i) {
    CodeFile* file = graph->order[i];
    CodeFile* near[NEAR_LIMIT];
    int count = nearby(graph, motion, grid, file - graph->files, near, ALIGN);
    if (!count) continue;
    double x = file->x, y = file->y, best = DBL_MAX;
    for (int dx = -3; dx <= 3; ++dx) {
      for (int dy = -3; dy <= 3; ++dy) {
        double tx = x + dx * step, ty = y + dy * step;
        double score = 2 * (dx * dx + dy * dy);
        if (file->busy) {
          double rx = fabs(remainder(tx / step, 4)), ry = fabs(remainder(ty / step, 4));
          score += 62 * (rx + ry);
        }
        for (int j = 0; j < count; ++j) {
          CodeFile* pad = near[j];
          double gap = spacing(file, pad);
          double rx = pad->x - tx, ry = pad->y - ty;
          if (rx * rx + ry * ry >= gap * gap) continue;
          double missing = gap - hypot(rx, ry);
          score += 2 * missing * missing;
        }
        for (unsigned j = 0; j < file->imports->len + file->users->len; ++j) {
          CodeFile* peer = adjacent(file, j);
          double rx = fabs(tx - peer->x), ry = fabs(ty - peer->y);
          double bend = MIN(MIN(rx, ry), fabs(rx - ry));
          score += MAX(rx, ry) + .414 * MIN(rx, ry) + MIN(27., bend * 2.5);
        }
        if (score >= best) continue;
        best = score;
        file->x = tx;
        file->y = ty;
      }
    }
  }
  for (int i = 0; i < graph->count; ++i) {
    graph->files[i].x = graph->files[i].x / step * CODE_PITCH;
    graph->files[i].y = graph->files[i].y / step * CODE_PITCH;
  }
}

// Bring a header and its implementation together on the routing grid.
// A leaf with no other neighbor can sit right against its parent, off-grid.
static bool dock(
  CodeGraph* graph, Motion* motion, int* grid, CodeFile* parent, CodeFile* file, bool pair) {
  int i = file - graph->files;
  CodeFile* near[NEAR_LIMIT];
  int count = nearby(graph, motion, grid, parent - graph->files, near, DOCK);
  if (count < 0) return false;
  double size = code_nodes_radius(file) + code_nodes_radius(parent);
  double gap = pair ? 14 : 2;
  if (parent->entry || file->entry) gap += 3;
  // Give sibling leaves evenly spaced positions. Face the first slot
  // toward a continuing dependency so that it has a clear way out.
  unsigned degree = parent->imports->len + parent->users->len;
  int leaves = 0;
  double origin = 0, largest = 0;
  for (unsigned k = 0; !pair && k < MIN(degree, NEAR_LIMIT); ++k) {
    CodeFile* peer = adjacent(parent, k);
    if (peer->imports->len + peer->users->len == 1) {
      largest = MAX(largest, code_nodes_radius(peer));
      ++leaves;
    } else {
      origin = atan2(peer->y - parent->y, peer->x - parent->x);
    }
  }
  bool fan = leaves >= 5;
  int steps = fan ? MIN(degree, 16u) : 32;
  double distance = size + gap * CODE_LANE_PITCH;
  if (fan) {
    double ring = (largest + 3) / sin(M_PI / steps);
    distance = MAX(distance, MIN(70., ring));
  }
  double best = DBL_MAX, x = file->x, y = file->y;
  // A full first ring needn't strand the remaining leaves. Try short
  // radial runs on the routing grid and reserve exits for the other links.
  int slots = pair ? steps : 3 * steps;
  for (int j = 0; j < slots; ++j) {
    int ring = j / steps;
    double angle = (j % steps) * 2 * M_PI / steps;
    if (fan) angle += origin;
    double reach = distance + 25 * ring;
    double dx = reach * cos(angle), dy = reach * sin(angle);
    if (pair || ring || reach > size + CODE_LEAF_GAP) {
      dx = round(dx / CODE_PITCH) * CODE_PITCH;
      dy = round(dy / CODE_PITCH) * CODE_PITCH;
    }
    double tx = parent->x + dx, ty = parent->y + dy;
    double cost = .18 * hypot(file->x - tx, file->y - ty) + 2 * fabs(hypot(dx, dy) - distance);
    CodeFile candidate = {.x = tx, .y = ty, .radius = file->radius};
    bool clear = true;
    for (int k = 0; k < count; ++k) {
      CodeFile* other = near[k];
      if (other == file) continue;
      bool leaf = other->imports->len + other->users->len == 1;
      bool sibling = !pair && leaf && adjacent(other, 0) == parent;
      double clearance = (sibling ? 2 : 10) * CODE_LANE_PITCH;
      double room = code_nodes_radius(file) + code_nodes_radius(other) + clearance;
      double rx = other->x - tx, ry = other->y - ty;
      if (rx * rx + ry * ry >= room * room) {
        if (ring && obstructs(parent, &candidate, other)) cost += 45;
        if (!sibling && rx * rx + ry * ry < (room + 5) * (room + 5)) cost += 80;
        continue;
      }
      clear = false;
      break;
    }
    if (!clear) continue;
    for (unsigned k = 0; k < file->imports->len + file->users->len; ++k) {
      CodeFile* peer = adjacent(file, k);
      if (peer == parent) continue;
      cost += hypot(peer->x - tx, peer->y - ty);
      // Prefer the side of the header that avoids cutting across nearby traces.
      if (!file->busy || cost >= best) continue;
      if (file->imports->len + file->users->len > NEAR_LIMIT) continue;
      for (int l = 0; l < count; ++l) {
        CodeFile* a = near[l];
        if (a == file || a == peer) continue;
        for (unsigned m = 0; m < a->imports->len; ++m) {
          CodeFile* b = adjacent(a, m);
          if (b != file && crosses(&candidate, peer, a, b)) cost += 50;
        }
      }
    }
    // Leave the exits towards the parent's other neighbors open.
    for (unsigned k = 0; k < MIN(degree, NEAR_LIMIT); ++k) {
      CodeFile* peer = adjacent(parent, k);
      if (peer == file) continue;
      if (!pair && peer->imports->len + peer->users->len == 1) continue;
      if (obstructs(parent, peer, &candidate)) cost += 95;
    }
    if (cost >= best) continue;
    best = cost;
    x = tx;
    y = ty;
  }
  if (best == DBL_MAX) return false;
  int* slot = grid + cell(motion[i].cx, motion[i].cy, graph->count);
  while (*slot != i) slot = &motion[*slot].next;
  *slot = motion[i].next;
  file->x = x;
  file->y = y;
  insert_pad(graph, motion, grid, i);
  return true;
}

static void compact(CodeGraph* graph, Motion* motion, int* grid) {
  AUTO_FREE bool* pinned = ZERO(bool, graph->count);
  memset(grid, -1, sizeof(int) * graph->count);
  for (int i = 0; i < graph->count; ++i) insert_pad(graph, motion, grid, i);
  for (int pass = 0; pass < 2; ++pass) {
    for (int i = 0; i < graph->count; ++i) {
      CodeFile* source = graph->order[i];
      for (unsigned j = 0; j < source->imports->len; ++j) {
        CodeLink link = at_index(source->imports, CodeLink, j);
        if (link.implementation != (pass == 0)) continue;
        CodeFile *a = source, *b = link.file;
        unsigned da = a->imports->len + a->users->len, db = b->imports->len + b->users->len;
        if (!link.implementation && MIN(da, db) != 1) continue;
        if (a->program && b->program && a->program != b->program) continue;
        if (da < db || (da == db && b->entry)) {
          a = link.file;
          b = source;
        }
        if (a->entry && b->entry) continue;
        int ia = a - graph->files, ib = b - graph->files;
        bool placed = !pinned[ib] && dock(graph, motion, grid, a, b, link.implementation);
        bool retry = !placed && link.implementation && !pinned[ia];
        if (retry) placed = dock(graph, motion, grid, b, a, true);
        if (placed) pinned[ia] = pinned[ib] = true;
      }
    }
  }
}

// Docking frees space around header pairs. Search progressively smaller
// grid steps, moving both ends together and preserving the gap between them.
static double pad_cost(CodeGraph* graph, Region* area, CodeFile* a, CodeFile* b, bool moving) {
  for (int i = 0; moving && i < graph->count; ++i) {
    CodeFile* c = graph->files + i;
    if (c == a || c == b) continue;
    double gap = code_nodes_radius(a) + code_nodes_radius(c) + 15 * CODE_LANE_PITCH;
    bool separate = a->folder != c->folder || a->program != c->program;
    if (separate || (a->entry && c->entry)) gap += 52;
    double dx = a->x - c->x, dy = a->y - c->y;
    if (dx * dx + dy * dy < gap * gap) return DBL_MAX;
  }
  double cost = 125 * crossings(area, a, b);
  for (unsigned j = 0; j < a->imports->len + a->users->len; ++j) {
    CodeFile* peer = adjacent(a, j);
    if (peer != b) cost += affinity(a, peer) * hypot(a->x - peer->x, a->y - peer->y);
  }
  return cost;
}

static void shift_pads(CodeFile* a, CodeFile* b, double dx, double dy) {
  a->x += dx;
  a->y += dy;
  if (!b) return;
  b->x += dx;
  b->y += dy;
}

// Shrink the gaps left by directory packing around small projects. Move
// pairs together and keep standalone tools on their side of the group.
static void compact_targets(CodeGraph* graph, CodeFolder* dir, CodePoint* targets) {
  if (dir->count < 2 || dir->count > NEAR_LIMIT) return;
  int end = dir->first + dir->count;
  double x = 0, y = 0, weight = 0;
  for (int i = dir->first; i < end; ++i) {
    CodeFile* file = graph->files + i;
    double w = isolated(file) ? .25 : 1;
    x += file->x * w;
    y += file->y * w;
    weight += w;
  }
  for (int i = dir->first; i < end; ++i) {
    CodeFile* file = graph->files + i;
    double pull = isolated(file) ? .58 : .38;
    targets[i].x = file->x + pull * (x / weight - file->x);
    targets[i].y = file->y + pull * (y / weight - file->y);
  }
}

static void settle_pads(CodeGraph* graph, Region* area) {
  CodeFolder root = {.count = graph->count};
  AUTO_FREE CodePoint* targets = ZERO(CodePoint, graph->count);
  if (graph->count <= NEAR_LIMIT) {
    compact_targets(graph, &root, targets);
  } else {
    for (int i = 0; i < graph->folders; ++i) compact_targets(graph, graph->groups + i, targets);
  }
  AUTO_FREE CodeFile** partner = ZERO(CodeFile*, graph->count);
  for (int i = 0; i < graph->count; ++i) {
    CodeFile* a = graph->files + i;
    for (unsigned j = 0; j < a->imports->len; ++j) {
      CodeFile* b = adjacent(a, j);
      area->edges[area->links++] = (Segment){a, b};
      double gap = hypot(a->x - b->x, a->y - b->y) - code_nodes_radius(a) - code_nodes_radius(b);
      if (gap > (link_at(a, j)->implementation ? CODE_PAIR_GAP : CODE_LEAF_GAP)) continue;
      // A file touching several others anchors the whole group.
      int k = b - graph->files;
      partner[i] = partner[i] ? a : b;
      partner[k] = partner[k] ? b : a;
    }
  }
  // Each candidate checks both pad clearance and projected crossings.
  area->budget = 240000000 / MAX(graph->count, area->links);
  for (int step = 12; step; step /= 2) {
    for (int i = 0; i < graph->count; ++i) {
      CodeFile *a = graph->files + i, *b = partner[i];
      CodeFolder* dir = graph->count > NEAR_LIMIT && a->folder ? a->folder : &root;
      bool small = dir->count >= 2 && dir->count <= NEAR_LIMIT;
      if (!small && (a->entry || isolated(a))) continue;
      bool busy = a->busy || (b && b->busy);
      if (!small && !busy) continue;
      if (!small && b && b->entry) continue;
      if (b && (b <= a || partner[b - graph->files] != a)) continue;
      int degree = a->imports->len + a->users->len;
      if (b) degree += b->imports->len + b->users->len;
      area->budget -= 9 * MAX(1, degree);
      if (area->budget < 0) return;
      double best = DBL_MAX, dx = 0, dy = 0;
      for (int j = -1; j <= 1; ++j) {
        for (int k = -1; k <= 1; ++k) {
          double x = j * step * CODE_PITCH, y = k * step * CODE_PITCH;
          shift_pads(a, b, x, y);
          bool moving = small || j || k;
          double cost = pad_cost(graph, area, a, b, moving) + 1.1 * hypot(x, y);
          if (small) cost += 1.6 * hypot(a->x - targets[i].x, a->y - targets[i].y);
          if (b && cost < best) cost += pad_cost(graph, area, b, a, moving);
          shift_pads(a, b, -x, -y);
          if (cost >= best) continue;
          best = cost;
          dx = x;
          dy = y;
        }
      }
      shift_pads(a, b, dx, dy);
    }
  }
}

// A spoke can be a file or a header and its implementation. Keep the
// header on the inside and let its implementation face the other users.
typedef struct {
  CodeFile *pin, *mate;
  double dx, dy, angle, sector;
} Spoke;

// A shared header anchors all its implementations and cannot move as a pair.
static CodeFile* partner(CodeFile* file) {
  CodeFile* other = NULL;
  for (unsigned j = 0; j < file->imports->len + file->users->len; ++j) {
    CodeLink* link = link_at(file, j);
    if (!link->implementation) continue;
    if (other) return file;
    other = link->file;
  }
  return other;
}

static void aim_spoke(Spoke* spoke, CodeFile* hub, CodeFile* file) {
  for (unsigned j = 0; j < file->imports->len + file->users->len; ++j) {
    CodeFile* peer = adjacent(file, j);
    if (peer == hub || peer == spoke->mate || peer == spoke->pin) continue;
    double dx = peer->x - hub->x, dy = peer->y - hub->y;
    double length = MAX(1., hypot(dx, dy));
    spoke->dx += dx / length;
    spoke->dy += dy / length;
  }
}

static int spoke_order(const void* a, const void* b) {
  const Spoke *p = a, *q = b;
  CodeFile *x = p->pin, *y = q->pin;
  if (p->sector != q->sector) return p->sector < q->sector ? -1 : 1;
  int order = directory_order(x, y);
  if (order) return order;
  if (p->angle != q->angle) return p->angle < q->angle ? -1 : 1;
  return (x > y) - (x < y);
}

static bool in_fan(const Spoke* spokes, int count, CodeFile* file) {
  for (int i = 0; i < count; ++i) {
    if (spokes[i].pin == file || spokes[i].mate == file) return true;
  }
  return false;
}

// Keep a directory in a single sector, then order its files by the
// direction of their remaining dependencies.
static bool order_spokes(Spoke* spokes, int count, double origin) {
  for (int i = 0; i < count; ++i) {
    Spoke* spoke = spokes + i;
    CodeFile* file = spoke->pin;
    double x = 0, y = 0;
    for (int j = 0; j < count; ++j) {
      CodeFile* other = spokes[j].pin;
      if (other == spoke->mate || (i != j && other == file)) return false;
      if (directory_order(file, other)) continue;
      x += spokes[j].dx;
      y += spokes[j].dy;
    }
    spoke->angle = remainder(atan2(spoke->dy, spoke->dx) - origin, 2 * M_PI);
    spoke->sector = remainder(atan2(y, x) - origin, 2 * M_PI);
  }
  stable_sort(spokes, count, sizeof(Spoke), spoke_order);
  return true;
}

static bool fit_fan(CodeGraph* graph, CodeFile* hub, const Spoke* spokes, int count, double tx,
  double ty, double radius, double clearance) {
  // Fit the entire group together. Reject a move if it would disturb
  // the surrounding programs or land on another group.
  for (int pass = 0; pass <= 4; ++pass) {
    bool clear = true;
    for (int i = 0; i < graph->count; ++i) {
      CodeFile* file = graph->files + i;
      if (file == hub) continue;
      double dx = tx - file->x, dy = ty - file->y;
      double room = clearance + code_nodes_radius(file);
      if (dx * dx + dy * dy >= room * room) continue;
      if (in_fan(spokes, count, file)) continue;
      if (pass == 4) return false;
      double push = (room + 5) / MAX(.01, hypot(dx, dy)) - 1;
      tx += dx * push;
      ty += dy * push;
      clear = false;
    }
    if (clear) break;
  }
  if (hypot(tx - hub->x, ty - hub->y) > radius + 40) return false;
  hub->x = tx;
  hub->y = ty;
  return true;
}

// If a hub is already paired or many of its links lead elsewhere,
// take the largest set of siblings instead of mixing unrelated files.
static int siblings(Spoke* spokes, int count, CodeFile* hub) {
  CodeFile* dir = hub;
  int best = 0;
  for (int i = 0; i < count; ++i) {
    CodeFile* candidate = spokes[i].pin;
    int n = 0;
    for (int j = 0; j < count; ++j) {
      if (!directory_order(candidate, spokes[j].pin)) ++n;
    }
    if (n < best || (n == best && directory_order(candidate, hub))) continue;
    dir = candidate;
    best = n;
  }
  int n = 0;
  for (int i = 0; i < count; ++i) {
    if (!directory_order(dir, spokes[i].pin)) spokes[n++] = spokes[i];
  }
  return n;
}

static void place_spokes(
  CodeFile* hub, Spoke* spokes, int count, double radius, double start, double step) {
  for (int i = 0; i < count; ++i) {
    CodeFile *pin = spokes[i].pin, *mate = spokes[i].mate;
    double dx = cos(start + i * step), dy = sin(start + i * step);
    pin->x = hub->x + radius * dx;
    pin->y = hub->y + radius * dy;
    if (!mate) continue;
    double reach = radius + code_nodes_radius(pin) + code_nodes_radius(mate) + 13 * CODE_LANE_PITCH;
    mate->x = hub->x + reach * dx;
    mate->y = hub->y + reach * dy;
  }
}

// A complete disk often won't fit around a paired or crowded hub.
// Try both directions and several arc widths with the hub held fixed.
// Score the actual dependencies and clearance of every file in the arc.
static bool fit_arc(CodeGraph* graph, Region* area, CodeFile* hub, Spoke* spokes, int count,
  double inner, double largest) {
  if (area->budget <= 0) return false;
  Move moves[NEAR_LIMIT * 2];
  int n = 0;
  for (int i = 0; i < count; ++i) {
    CodeFile *a = spokes[i].pin, *b = spokes[i].mate;
    moves[n++] = (Move){a, a->x, a->y, a->x, a->y};
    if (b) moves[n++] = (Move){b, b->x, b->y, b->x, b->y};
  }
  // Allow a modest increase in wire length for an evenly spaced arc.
  double best = 80 * count;
  for (int i = 0; i < n; ++i) {
    CodeFile* file = moves[i].file;
    best += pad_cost(graph, area, file, partner(file), false);
  }
  bool improved = false;
  for (int arc = 2; arc <= 4; ++arc) {
    double pitch = M_PI_2 * arc / count;
    double chord = sin(.5 * pitch);
    double gap = 24 * CODE_LANE_PITCH, padding = 9 * CODE_LANE_PITCH;
    double radius = MAX(code_nodes_radius(hub) + inner + gap, (inner + padding) / chord);
    radius = MAX(radius, (largest + padding) / chord - gap);
    for (int k = 0; k < 48 && area->budget > 0; ++k) {
      double start = M_PI * (k / 2) / 12;
      place_spokes(hub, spokes, count, radius, start, k % 2 ? pitch : -pitch);
      double cost = 0;
      for (int j = 0; j < n && cost < best; ++j) {
        CodeFile* file = moves[j].file;
        area->budget -= 1 + file->imports->len + file->users->len;
        cost += pad_cost(graph, area, file, partner(file), true);
        cost += .25 * hypot(moves[j].x - file->x, moves[j].y - file->y);
      }
      if (cost >= best) continue;
      improved = true;
      best = cost;
      for (int j = 0; j < n; ++j) {
        moves[j].best_x = moves[j].file->x;
        moves[j].best_y = moves[j].file->y;
      }
    }
  }
  for (int j = 0; j < n; ++j) {
    moves[j].file->x = moves[j].best_x;
    moves[j].file->y = moves[j].best_y;
  }
  return improved;
}

static bool arrange_spokes(
  CodeGraph* graph, Region* area, CodeFile* hub, Spoke* spokes, int count, bool partial) {
  unsigned degree = hub->imports->len + hub->users->len;
  double mx = 0, my = 0, largest = 0, inner = 0;
  int branches = 0;
  for (int i = 0; i < count; ++i) {
    Spoke* spoke = spokes + i;
    CodeFile *pin = spoke->pin, *mate = spoke->mate;
    if (pin->imports->len + pin->users->len > 1) ++branches;
    inner = MAX(inner, code_nodes_radius(pin));
    if (mate) largest = MAX(largest, code_nodes_radius(mate));
    mx += spoke->dx;
    my += spoke->dy;
  }
  largest = MAX(largest, inner);
  if (!branches && (count < 5 || count < ( int )degree - 1)) partial = true;
  if (!order_spokes(spokes, count, atan2(my, mx))) return false;
  if (partial || count <= 8) return fit_arc(graph, area, hub, spokes, count, inner, largest);
  double directed = MIN(1., hypot(mx, my) / count);
  double step = branches ? M_PI * (2 - .65 * directed) / count : 2 * M_PI / degree;
  double chord = sin(.5 * step);
  double reach = code_nodes_radius(hub) + inner + 21 * CODE_LANE_PITCH;
  double radius = MAX(reach, (inner + 6 * CODE_LANE_PITCH) / chord);
  radius = MAX(radius, (largest + 4 * CODE_LANE_PITCH) / chord - 24 * CODE_LANE_PITCH);
  // Rotate the fan to face its outgoing connections without permuting
  // folders. The best common rotation is the direction of their sum
  // after subtracting each spoke's angle relative to the first one.
  double x = 0, y = 0, cx = 0, cy = 0;
  for (int i = 0; i < count; ++i) {
    double c = cos(i * step), s = sin(i * step);
    x += c * spokes[i].dx + s * spokes[i].dy;
    y += c * spokes[i].dy - s * spokes[i].dx;
    cx += spokes[i].pin->x;
    cy += spokes[i].pin->y;
  }
  double start = atan2(y, x);
  if (!branches && ( int )degree > count) {
    for (unsigned j = 0; j < degree; ++j) {
      CodeFile* peer = adjacent(hub, j);
      if (!in_fan(spokes, count, peer)) start = atan2(peer->y - hub->y, peer->x - hub->x) + step;
    }
  }
  double tx = hub->x + .5 * (cx / count - hub->x);
  double ty = hub->y + .5 * (cy / count - hub->y);
  double clearance = radius + (branches ? 3 * largest + 25 : inner + 10);
  bool fits = fit_fan(graph, hub, spokes, count, tx, ty, radius, clearance);
  if (!fits) return fit_arc(graph, area, hub, spokes, count, inner, largest);
  place_spokes(hub, spokes, count, radius, start, step);
  return true;
}

static void fan_out(CodeGraph* graph, Region* area, CodeFile* hub, bool* placed) {
  unsigned degree = hub->imports->len + hub->users->len;
  if (degree < 3 || degree > NEAR_LIMIT || placed[hub - graph->files]) return;
  Spoke spokes[NEAR_LIMIT] = {0};
  int count = 0;
  for (unsigned j = 0; j < degree; ++j) {
    CodeFile* pin = adjacent(hub, j);
    if (pin == hub || pin->entry || link_at(hub, j)->implementation) continue;
    if (pin->program != hub->program || pin->folder != hub->folder) continue;
    if (placed[pin - graph->files] || pin->imports->len + pin->users->len > 5) continue;
    if (in_fan(spokes, count, pin)) continue;
    CodeFile* mate = partner(pin);
    if (mate) {
      if (mate == pin || mate == hub) continue;
      if (mate->entry || mate->program != hub->program) continue;
      if (mate->folder != hub->folder || placed[mate - graph->files]) continue;
      if (mate->imports->len + mate->users->len > 6 || partner(mate) != pin) continue;
    }
    Spoke* spoke = spokes + count++;
    spoke->pin = pin;
    spoke->mate = mate;
    aim_spoke(spoke, hub, pin);
    if (mate) aim_spoke(spoke, hub, mate);
  }
  if (count < 3) return;
  bool partial = partner(hub) || 2 * count < ( int )degree;
  if (partial) count = siblings(spokes, count, hub);
  if (count < 3) return;
  if (!arrange_spokes(graph, area, hub, spokes, count, partial)) {
    if (partial) return;
    int subset = siblings(spokes, count, hub);
    if (subset < 3 || subset == count) return;
    count = subset;
    if (!arrange_spokes(graph, area, hub, spokes, count, true)) return;
  }
  placed[hub - graph->files] = true;
  for (int i = 0; i < count; ++i) {
    placed[spokes[i].pin - graph->files] = true;
    if (spokes[i].mate) placed[spokes[i].mate - graph->files] = true;
  }
}

// A circle large enough for a directory before docking can be much
// larger than its final footprint. Close excess space without changing
// any of the internal positions or the order of the files.
static void pull_group(CodeGraph* graph, CodeFile* group, CodeFile* end, int* budget) {
  CodeFile* limit = graph->files + graph->count;
  double x = 0, y = 0;
  int links = 0;
  for (CodeFile* a = group; a < end; ++a) {
    for (unsigned j = 0; j < a->imports->len + a->users->len; ++j) {
      CodeFile* b = adjacent(a, j);
      if (b >= group && b < end) continue;
      // A nested program can interrupt a directory in the sorted file list.
      if (a->folder == b->folder && a->program == b->program) return;
      x += b->x - a->x;
      y += b->y - a->y;
      ++links;
    }
  }
  if (!links) return;
  double length = hypot(x, y);
  double travel = .45 * length / links;
  if (travel < CODE_PITCH) return;
  for (CodeFile* a = group; a < end; ++a) {
    if (--*budget < 0) return;
    for (CodeFile* b = graph->files; b < limit; ++b) {
      if (b >= group && b < end) continue;
      double gap = hypot(a->x - b->x, a->y - b->y) - code_nodes_radius(a) - code_nodes_radius(b);
      travel = MIN(travel, gap - 100);
      if (travel < CODE_PITCH) return;
    }
  }
  double dx = round(x * travel / length / CODE_PITCH) * CODE_PITCH;
  double dy = round(y * travel / length / CODE_PITCH) * CODE_PITCH;
  for (CodeFile* a = group; a < end; ++a) {
    a->x += dx;
    a->y += dy;
  }
}

static void close_gaps(CodeGraph* graph) {
  int budget = 12000000 / graph->count;
  CodeFile* limit = graph->files + graph->count;
  for (CodeFile* first = graph->files; first < limit && budget > 0;) {
    CodeFile* end = first + 1;
    while (end < limit && end->folder == first->folder && end->program == first->program) ++end;
    if (first->folder || first->program) pull_group(graph, first, end, &budget);
    first = end;
  }
}

void code_nodes_layout(CodeGraph* graph) {
  int n = graph->count;
  if (!n) return;
  AUTO_FREE Motion* motion = ZERO(Motion, n);
  AUTO_FREE int* grid = ALLOC(int, n);
  AUTO_FREE Anchor* anchors = ALLOC(Anchor, n);
  seed(graph);
  for (int i = 0; i < n; ++i) {
    CodeFile* file = graph->files + i;
    anchors[i].x = file->x;
    anchors[i].y = file->y;
    anchors[i].pull = .055 + .012 * sqrt(file->users->len);
    if (file->entry) anchors[i].pull = .12;
  }
  int steps = CLAMP(80000 / n, 12, 90);
  // Once springs settle, clear traffic between folders, then leave two
  // spacing-only passes so clearing a path cannot stack two nodes.
  int passes = steps + MIN(12, steps / 2);
  for (int step = 0; step < passes; ++step) {
    memset(grid, -1, sizeof(int) * n);
    memset(motion, 0, sizeof(Motion) * n);
    double cooling = 1. - ( double )step / steps;
    double settle = CLAMP(cooling * 6 - .5, 0., 1.);
    bool finish = settle == 0;
    Clearance mode = finish ? BETWEEN_FOLDERS : ALL_LINKS;
    if (step >= steps) mode = OUTSIDE_FOLDERS;
    bool route = step > steps / 3 && step < passes - 2;
    for (int i = 0; i < n; ++i) repel(graph, motion, grid, i, finish);
    for (int i = 0; i < n; ++i) {
      CodeFile* file = graph->files + i;
      motion[i].dx += (anchors[i].x - file->x) * anchors[i].pull * settle;
      motion[i].dy += (anchors[i].y - file->y) * anchors[i].pull * settle;
      for (unsigned j = 0; j < file->imports->len; ++j) {
        CodeFile* dep = at_index(file->imports, CodeLink, j).file;
        if (finish && file->folder == dep->folder) continue;
        if (route) clear_route(graph, motion, grid, file, dep, mode);
        if (finish) continue;
        double dx = dep->x - file->x, dy = dep->y - file->y;
        double length = sqrt(dx * dx + dy * dy + .01);
        // Pull the endpoints of long links to the facing edges of nearby groups.
        // Cap the force so a shared header cannot collapse the whole layout.
        double pull = CLAMP(length - 56, 0., 165.) * .072 * settle / length;
        if (at_index(file->imports, CodeLink, j).implementation) pull *= 3;
        double spread = sqrt(1 + file->imports->len * .45);
        double shared = sqrt(1 + dep->users->len * .45);
        Motion* other = motion + (dep - graph->files);
        motion[i].dx += dx * pull / spread;
        motion[i].dy += dy * pull / spread;
        other->dx -= dx * pull / shared;
        other->dy -= dy * pull / shared;
      }
    }
    int remaining = steps - step;
    // Let the springs move the initial seed before searching for crossings.
    bool settling = remaining > 0 && remaining <= 12;
    if (step > 0 && settling && remaining % 3 == 0) {
      const double stride[] = {11, 22, 44, 82};
      untangle(graph, motion, grid, stride[remaining / 3 - 1]);
    }
    for (int i = 0; i < n; ++i) {
      CodeFile* file = graph->files + i;
      double speed = hypot(motion[i].dx, motion[i].dy);
      double gain = MIN(.95, (2 + 10 * cooling) / MAX(.01, speed));
      if (finish) gain = MIN(.9, 8. / MAX(.01, speed));
      file->x += motion[i].dx * gain;
      file->y += motion[i].dy * gain;
    }
  }
  refine(graph);
  tighten(graph, motion, grid);
  align_pads(graph, motion, grid);
  AUTO_FREE Segment* edges = ALLOC(Segment, graph->links);
  assign_slots(graph, edges);
  compact(graph, motion, grid);
  Region area = {.edges = edges};
  settle_pads(graph, &area);
  AUTO_FREE bool* placed = ZERO(bool, n);
  area.budget = 120000000 / MAX(n, area.links);
  for (int i = 0; i < n; ++i) fan_out(graph, &area, graph->order[i], placed);
  close_gaps(graph);
}
