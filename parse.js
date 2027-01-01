// Keep unresolved names in the cache. Adding a file can change an existing include or import.
function lineCounter(text) {
  let pos = 0,
    line = 1;
  return offset => {
    while (pos < offset) if (text.charCodeAt(pos++) === 10) line++;
    return line;
  };
}

const header = /\.(?:h|hh|hpp|hxx|cuh)$/;
const lexeme =
  /\/\/[^\n]*|\/\*[\s\S]*?(?:\*\/|$)|R"(\w*)\([\s\S]*?\)\1"|"(?:\\[\s\S]|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'/g;
const include = /^[ \t]*#[ \t]*include[ \t]*(?:"([^"\n]+)"|<([^>\n]+)>)/gm;
const main = /\b(?:main|wmain|WinMain|wWinMain)\s*\([^;{}]*\)\s*\{/;
const blank = token => ' ' + '\n'.repeat(token.split('\n').length - 1);

// Only declarations matter for pairing. Leave the braces of function bodies in place
// so the grammar can still distinguish a definition from a prototype.
function declarations(text) {
  let depth = 0,
    start = 0,
    result = '';
  for (const { index, 0: brace } of text.matchAll(/[{}]/g)) {
    if (depth) {
      depth += brace === '{' ? 1 : -1;
      if (!depth) start = index;
    } else if (brace === '{' && /\)\s*$/.test(text.slice(Math.max(0, index - 80), index))) {
      result += text.slice(start, index + 1);
      depth = 1;
    }
  }
  return result + (depth ? '}' : text.slice(start));
}

function functions(text, prototypes) {
  const names = new Set();
  const tree = require('@lezer/cpp').parser.parse(text);
  tree.iterate({
    enter(cursor) {
      if (cursor.name === 'FunctionDefinition' && prototypes) return false;
      if (cursor.name !== 'FunctionDeclarator') return;
      const node = cursor.node;
      let owner = node.parent;
      while (/^(?:Pointer|Reference|Parenthesized|Function)Declarator$/.test(owner.name))
        owner = owner.parent;
      if (prototypes) {
        if (owner.name !== 'Declaration' && owner.name !== 'FieldDeclaration') return;
      } else if (owner.name !== 'FunctionDefinition' || owner.getChild('static')) return;
      let name = node.firstChild;
      if (name?.name === 'ScopedIdentifier') name = name.lastChild;
      if (name && /^(Identifier|FieldIdentifier|DestructorName|OperatorName)$/.test(name.name))
        names.add(text.slice(name.from, name.to));
    }
  });
  return names;
}

function readC(file, source) {
  const imports = [];
  const text = source.replace(lexeme, token =>
    token.startsWith('/') || token.startsWith('R"') ? blank(token) : token
  );
  // Replace continuations without moving the physical start of later directives.
  const line = lineCounter(text);
  for (const match of text.replace(/\\\r?\n/g, s => ' '.repeat(s.length)).matchAll(include)) {
    imports.push({ name: match[1] || match[2], quoted: !!match[1], line: line(match.index) });
  }
  const clean = text
    .replace(lexeme, token => (token === '"C"' ? token : blank(token)))
    .replace(/\\\r?\n/g, '\x01')
    .replace(/^[ \t]*#[^\n]*/gm, directive => directive.replace(/[^\x01]/g, ''))
    .replaceAll('\x01', '\n');
  const start = main.exec(clean);
  const entry = start ? lineCounter(clean)(start.index) : 0;
  const symbols = functions(declarations(clean), header.test(file));
  return { imports, entry, symbols };
}

function readImport(node, text, line, imports) {
  const from = node.firstChild.name === 'from';
  let base = '',
    name = '',
    alias = false;
  for (let token = node.firstChild; token; token = token.nextSibling) {
    switch (token.name) {
      case 'import':
        base = name;
        name = '';
        break;
      case 'as':
        alias = true;
        break;
      case ',':
        if (name) imports.push({ from, base, name, line });
        alias = false;
        name = '';
        break;
      case '.':
      case 'Ellipsis':
      case 'VariableName':
      case '*':
        if (!alias) name += text.slice(token.from, token.to);
    }
  }
  if (name) imports.push({ from, base, name, line });
}

function readPython(file, text) {
  const tree = require('@lezer/python').parser.parse(text);
  const line = lineCounter(text);
  // Resolve outer scopes first, retaining source order within each level.
  const scopes = [];
  let depth = 0,
    guard = 0,
    call = 0,
    invalid = false;
  tree.iterate({
    enter(cursor) {
      if (cursor.type.isError) invalid = true;
      if (cursor.name === 'Body') depth++;
      if (cursor.name === 'ImportStatement') {
        scopes[depth] ??= [];
        readImport(cursor.node, text, line(cursor.from), scopes[depth]);
        return;
      }
      if (cursor.name !== 'IfStatement' && cursor.name !== 'ExpressionStatement') return;
      const node = cursor.node;
      const parent = node.parent.name === 'StatementGroup' ? node.parent.parent : node.parent;
      if (parent.name !== 'Script') return;
      if (node.name === 'ExpressionStatement') {
        if (!call && node.firstChild?.name === 'CallExpression') call = line(node.from);
        return;
      }
      const condition = node.firstChild.nextSibling;
      if (!condition || guard) return;
      const test = text.slice(condition.from, condition.to).replace(/[\s()]/g, '');
      if (/^(?:__name__==["']__main__["']|["']__main__["']==__name__)$/.test(test)) guard = line(node.from);
    },
    leave(cursor) {
      if (cursor.name === 'Body') depth--;
    }
  });
  const executable = text.startsWith('#!') || /(^|\/)__main__\.py$/.test(file);
  if (invalid) return { imports: [], entry: 0, skipped: true };
  return { imports: scopes.flat(), entry: guard || (executable ? 1 : call) };
}

module.exports = { readC, readPython, header };
