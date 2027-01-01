#include "worker.h"
#include "internal.h"

#include <string.h>

static CodeGraph graph;
static char* path;

char* begin_graph(int count, unsigned bytes) {
  graph.count = count;
  graph.files = ZERO(CodeFile, count);
  graph.order = ALLOC(CodeFile*, count);
  path = ALLOC(char, bytes);
  return path;
}

void add_file(int id, int rank, int entry, double x, double y, double radius, bool busy) {
  CodeFile* file = graph.files + id;
  graph.order[rank] = file;
  file->path = path;
  const char* slash = strrchr(path, '/');
  file->name = slash ? slash + 1 : path;
  path += strlen(path) + 1;
  file->entry = entry;
  if (entry) ++graph.entries;
  file->x = x;
  file->y = y;
  file->radius = radius;
  file->busy = busy;
  file->imports = array_new(sizeof(CodeLink), 0);
  file->users = array_new(sizeof(CodeLink), 0);
}

void add_link(int consumer, int provider, bool pair) {
  CodeFile *a = graph.files + consumer, *b = graph.files + provider;
  CodeLink out = {b, pair}, in = {a, pair};
  append(a->imports, out);
  append(b->users, in);
  ++graph.links;
}

static void emit_routes(CodeRoutes* routes) {
  for (int i = 0; i < routes->links; ++i) {
    CodeTrace* t = routes->traces + i;
    if (!t->count) continue;
    emit_trace(t->from, t->to, routes->pads[t->to].trunk, routes->pads[t->from].trunk);
    CodeLane lane = {0};
    for (unsigned j = 1; j < t->count; ++j) {
      CodePoint* p = &at_index(routes->points, CodePoint, t->start + j - 1);
      if (!code_nodes_lane(NULL, &lane, p[0], p[1])) continue;
      emit_lane(lane.x, lane.y, lane.tx, lane.ty, p->start, p->finish, p->lanes, p->height);
    }
  }
  for (unsigned i = 0; i < routes->contacts->len; ++i) {
    CodeTrace t = at_index(routes->contacts, CodeTrace, i);
    emit_contact(t.from, t.to, t.pair);
  }
  for (unsigned i = 0; i < routes->shadows->len; ++i) {
    CodeShadow s = at_index(routes->shadows, CodeShadow, i);
    Matrix m = s.footprint;
    emit_shadow(m.xx, m.yx, m.xy, m.yy, m.x0, m.y0, s.height);
  }
}

bool run_graph(bool dragging) {
  if (!dragging) code_nodes_layout(&graph);
  for (int i = 0; i < graph.count; ++i) {
    CodeFile* file = graph.files + i;
    emit_pad(file->x, file->y, file->radius, file->busy);
  }
  for (int i = 0; i < graph.folders; ++i) {
    CodeFolder* dir = graph.groups + i;
    emit_folder(dir->name, dir->first, dir->count);
  }
  CodeRoutes* routes = code_nodes_routes_new(&graph);
  code_nodes_route(routes, dragging);
  emit_routes(routes);
  return routes->incomplete;
}
