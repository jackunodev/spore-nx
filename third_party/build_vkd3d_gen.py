"""Stand-in for bison and flex, which this PC does not have. Covers exactly what vkd3d-shader's grammars use.
usage: build_vkd3d_gen.py y in.y out.tab.c out.tab.h  |  build_vkd3d_gen.py l in.l out.yy.c
Parser: LALR(1), shift preferred, default reductions as in bison (a state with a single reduction does not read the next token,
which matters because the HLSL lexer looks names up in the current scope). No error recovery; the grammars have none."""
import collections, os, re, sys


def block(s, i):
    """End of the brace block starting at s[i], skipping strings and comments."""
    depth = 0
    while True:
        c = s[i]
        if s.startswith('/*', i):
            i = s.index('*/', i) + 2
            continue
        if s.startswith('//', i):
            i = s.index('\n', i)
            continue
        if c in '"\'':
            i += 1
            while s[i] != c:
                i += 2 if s[i] == '\\' else 1
        elif c == '{':
            depth += 1
        elif c == '}':
            depth -= 1
            if not depth:
                return i + 1
        i += 1


def pack(rows):
    """Overlay sparse rows {column: value} in one array. Returns row offsets, values and owners' columns."""
    table, check, off = {}, {}, [0] * len(rows)
    seen = {}
    for k in sorted(range(len(rows)), key=lambda k: -len(rows[k])):
        r = rows[k]
        if not r:
            off[k] = None
            continue
        key = tuple(sorted(r.items()))
        if key in seen:
            off[k] = seen[key]
            continue
        d = -min(r)
        while any(d + c in table for c in r) or d in seen.values():       # distinct offsets keep the column check exact
            d += 1
        for c, v in r.items():
            table[d + c], check[d + c] = v, c
        off[k] = seen[key] = d
    n = max(table) + 1 if table else 1
    return off, [table.get(i, 0) for i in range(n)], [check.get(i, -1) for i in range(n)]


def array(name, v, t=None):
    if t is None:
        t = 'short' if v and min(v) >= -32768 and max(v) < 32768 else 'int'
    out = ['static const %s %s[%d] = {' % (t, name, max(1, len(v)))]
    for i in range(0, len(v), 24):
        out.append('    ' + ','.join(map(str, v[i:i + 24])) + ',')
    return '\n'.join(out + ['};'])


# ---------------------------------------------------------------- grammar
def grammar(path):
    s = open(path, encoding='utf-8').read()
    g = dict(code={'requires': '', 'provides': '', '': ''}, tokens=[], alias={}, tag={}, destr=[], params=[], lex=[], define={}, expect=0)
    i = 0
    token = re.compile(r'\s+|/\*.*?\*/|//[^\n]*|(?P<sec>%%)|%(?P<dir>[a-z-]+)|(?P<tag><\w+>)|(?P<id>[A-Za-z_$][\w.]*)|(?P<str>"(?:[^"\\]|\\.)*")|(?P<chr>\'(?:[^\'\\]|\\.)\')'
                       r'|(?P<num>\d+)|(?P<brace>\{)|(?P<op>[:|;])', re.S)

    def tokens(i):
        while i < len(s):
            m = token.match(s, i)
            if not m:
                raise SystemExit('%s: cannot read %r' % (path, s[i:i + 40]))
            i = m.end()
            k = m.lastgroup
            if k == 'brace':
                e = block(s, i - 1)
                yield 'brace', s[i:e - 1]
                i = e
            elif k:
                yield k, m[k]

    toks = list(tokens(0))
    p = 0
    while toks[p][0] != 'sec':
        k, d = toks[p]
        p += 1
        if k == 'op':
            continue
        assert k == 'dir', toks[p - 1]
        args = []
        while toks[p][0] not in ('dir', 'sec'):
            args.append(toks[p])
            p += 1
        if d == 'code':
            g['code'][args[0][1] if args[0][0] == 'id' else ''] += args[-1][1]
        elif d == 'union':
            g['union'] = args[0][1]
        elif d in ('token', 'type'):
            tag = None
            for k, v in args:
                if k == 'tag':
                    tag = v[1:-1]
                elif k == 'str':
                    g['alias'][v] = last
                elif k in ('id', 'chr'):
                    last = v
                    if d == 'token' and v not in g['tokens']:
                        g['tokens'].append(v)
                    if tag:
                        g['tag'][v] = tag
        elif d == 'destructor':
            g['destr'].append((args[0][1], [v for k, v in args[1:] if k in ('id', 'tag')]))
        elif d == 'define':
            g['define'][args[0][1]] = args[1][1] if len(args) > 1 else ''
        elif d == 'expect':
            g['expect'] = int(args[0][1])
        elif d in ('parse-param', 'lex-param'):
            g['params' if d[0] == 'p' else 'lex'].append(args[0][1])
        elif d != 'locations':
            raise SystemExit('unknown directive %' + d)
    p += 1
    prods, lhs, rhs = [], None, None           # (left, [symbols], action, first stack offset)
    mids = []

    def finish():
        if lhs is None:
            return
        act = None
        if rhs and rhs[-1][0] == 'brace':
            act = rhs.pop()[1]
        syms = []
        for k, v in rhs:
            if k == 'brace':                    # an action in the middle becomes an empty rule of its own
                name = '$@%d' % (len(mids) + 1)
                mids.append((name, [], v, len(syms)))
                syms.append(name)
            else:
                syms.append(g['alias'].get(v, v))
        prods.append((lhs, syms, act, len(syms)))
    while p < len(toks):
        k, v = toks[p]
        if k == 'sec':
            break
        if k == 'id' and toks[p + 1] == ('op', ':'):
            finish()
            lhs, rhs = v, []
            p += 2
            continue
        if k == 'op':
            finish()
            if v == '|':
                rhs = []
            else:
                lhs = None
        elif k == 'dir':
            assert v == 'empty', v
        else:
            rhs.append((k, v))
        p += 1
    finish()
    g['prods'] = prods + mids
    return g


def lalr(g):
    """States, shifts/gotos and reductions of the LALR(1) automaton."""
    start = g['prods'][0][0]
    prods = [('$accept', [start, '$end'], None, 2)] + g['prods']
    nts = list(dict.fromkeys(p[0] for p in prods))
    N = set(nts)
    terms = ['$end', '$error', '$undefined'] + g['tokens']
    for p in prods:
        for x in p[1]:
            if x not in N and x not in terms:
                if x[0] != "'":
                    raise SystemExit('undefined symbol ' + x)
                terms.append(x)
    by = collections.defaultdict(list)
    for k, p in enumerate(prods):
        by[p[0]].append(k)
    null, n = set(), -1
    while n != len(null):
        n = len(null)
        null |= {p[0] for p in prods if all(x in null for x in p[1])}

    def closure(kernel):
        out, seen = list(kernel), set()
        for k, d in out:
            r = prods[k][1]
            if d < len(r) and r[d] in N and r[d] not in seen:
                seen.add(r[d])
                out += [(j, 0) for j in by[r[d]] if (j, 0) not in kernel]
        return out
    states, index, go, items = [((0, 0),)], {((0, 0),): 0}, [], []
    for k in states:
        c = closure(k)
        items.append(c)
        nxt = {}
        for q, d in c:
            if d < len(prods[q][1]):
                nxt.setdefault(prods[q][1][d], set()).add((q, d + 1))
        row = {}
        for x, kern in nxt.items():
            kern = tuple(sorted(kern))
            if kern not in index:
                index[kern] = len(states)
                states.append(kern)
            row[x] = index[kern]
        go.append(row)
    # lookaheads: DeRemer and Pennello
    bit = {t: 1 << i for i, t in enumerate(terms)}
    trans = [(s, x) for s in range(len(states)) for x in go[s] if x in N]
    dr, reads, inc, back = {}, {}, collections.defaultdict(list), collections.defaultdict(list)
    for s, x in trans:
        r = go[s][x]
        dr[s, x] = sum(bit[t] for t in go[r] if t not in N)
        reads[s, x] = [(r, t) for t in go[r] if t in null]
        for k in by[x]:
            q, rhs = s, prods[k][1]
            for d, t in enumerate(rhs):
                if t in N and all(u in null for u in rhs[d + 1:]):
                    inc[q, t].append((s, x))
                q = go[q][t]
            back[q, k].append((s, x))

    def digraph(rel, f):
        f = dict(f)
        changed = True
        order = list(f)
        while changed:                          # plain iteration to the fixed point is fast enough here
            changed = False
            for a in order:
                v = f[a]
                for b in rel.get(a, ()):
                    v |= f[b]
                if v != f[a]:
                    f[a] = v
                    changed = True
            order.reverse()
        return f
    follow = digraph(inc, digraph(reads, dr))
    red, sr, rr = [], 0, 0
    for s in range(len(states)):
        row, shift = {}, sum(bit[t] for t in go[s] if t not in N)
        for k, d in sorted(i for i in items[s] if i[1] == len(prods[i[0]][1]) and i[0]):
            la = 0
            for t in back[s, k]:
                la |= follow[t]
            sr += bin(la & shift).count('1')
            la &= ~shift
            for i, t in enumerate(terms):
                if la >> i & 1:
                    if t in row:
                        rr += 1
                    else:
                        row[t] = k
        red.append(row)
    print('%d tokens, %d nonterminals, %d rules, %d states, conflicts: %d shift/reduce, %d reduce/reduce' % (len(terms), len(nts), len(prods), len(states), sr, rr))
    if sr != g['expect'] or rr:
        raise SystemExit('expected %d shift/reduce conflicts' % g['expect'])
    return prods, terms, nts, go, red


PARSER = r'''
#include <stdlib.h>
#include <string.h>
#define YYSTYPE @P@STYPE
#define YYLTYPE @P@LTYPE
#define yyparse @p@parse
#define yylex @p@lex
#define yyerror @p@error
#define YYRHSLOC(Rhs, K) ((Rhs)[K])
#define YYABORT goto yyabortlab
#define YYACCEPT goto yyacceptlab
enum { YYEMPTY = -2, YYMAXDEPTH = 10000 };
'''
DRIVER = r'''
typedef struct { short state, sym; } yyss_t;

static int yyaction(int state, int sym)         /* > 0 shift to state - 1, < 0 reduce rule, 0 error */
{
    if (yypact[state] != YYNONE)
    {
        int i = yypact[state] + sym;
        if (i >= 0 && i < YYNTABLE && yycheck[i] == sym)
            return yytable[i];
    }
    return -yydefact[state];
}

static void yydestruct(int yykind, YYSTYPE *yyvaluep, YYLTYPE *yylocp@PARMS@)
{
    (void)yyvaluep; (void)yylocp;@VOIDS@
    switch (yykind)
    {
@DESTR@
        default: break;
    }
}

static void yysyntax_error(char *msg, size_t size, int state, int sym)
{
    int n = 0, count = 0, i;
    size_t at = snprintf(msg, size, "syntax error, unexpected %s", yytname[sym]);
    if (yypact[state] != YYNONE)
        for (i = 0; i < YYNTOKENS; ++i)
            if (i != 1 && yyaction(state, i) != -yydefact[state])
                ++count;
    if (!count || count > 4)
        return;
    for (i = 0; i < YYNTOKENS && at < size; ++i)
        if (i != 1 && yyaction(state, i) != -yydefact[state])
            at += snprintf(msg + at, size - at, "%s%s", n++ ? " or " : ", expecting ", yytname[i]);
}

int yyparse(@PARSEPARMS@)
{
    int yychar = YYEMPTY, yysym = 0, yystate = 0, yylen = 0, yyresult, yyn, yytop = 0, yycap = 200;
    yyss_t *yyss = malloc(yycap * sizeof(*yyss));
    YYSTYPE *yyvs = malloc(yycap * sizeof(*yyvs)), *yyvsp, yylval, yyval;
    YYLTYPE *yyls = malloc(yycap * sizeof(*yyls)), *yylsp, yylloc, yyloc;

    if (!yyss || !yyvs || !yyls)
        goto yyexhaustedlab;
    memset(&yylval, 0, sizeof(yylval));
    memset(&yylloc, 0, sizeof(yylloc));
    memset(&yyvs[0], 0, sizeof(yyvs[0]));
    yyls[0] = yylloc;
    yyss[0].state = yyss[0].sym = 0;
    for (;;)
    {
        yystate = yyss[yytop].state;
        yylen = 0;
        if (yypact[yystate] == YYNONE)
        {
            yyn = -yydefact[yystate];           /* the next token is not needed and must not be read yet */
        }
        else
        {
            if (yychar == YYEMPTY)
            {
                yychar = yylex(&yylval, &yylloc@LEX@);
                yysym = yychar <= 0 ? 0 : yychar < YYNTRANSLATE ? yytranslate[yychar] : 2;
            }
            yyn = yyaction(yystate, yysym);
        }
        if (!yyn)
        {
            char yymsg[256];
            if (yychar == YYEMPTY)
                yysym = 2;
            yysyntax_error(yymsg, sizeof(yymsg), yystate, yysym);
            yyerror(&yylloc@ARGS@, yymsg);
            goto yyabortlab;
        }
        if (yytop + 2 > yycap)
        {
            void *a, *b, *c;
            if (yycap >= YYMAXDEPTH)
                goto yyexhaustedlab;
            yycap *= 2;
            if ((a = realloc(yyss, yycap * sizeof(*yyss)))) yyss = a;
            if ((b = realloc(yyvs, yycap * sizeof(*yyvs)))) yyvs = b;
            if ((c = realloc(yyls, yycap * sizeof(*yyls)))) yyls = c;
            if (!a || !b || !c)
                goto yyexhaustedlab;
        }
        if (yyn > 0)
        {
            if (!yysym)
                YYACCEPT;
            ++yytop;
            yyss[yytop].state = yyn - 1;
            yyss[yytop].sym = yysym;
            yyvs[yytop] = yylval;
            yyls[yytop] = yylloc;
            yychar = YYEMPTY;
            continue;
        }
        yyn = -yyn;
        yylen = yyr2[yyn];
        yyvsp = yyvs + yytop;
        yylsp = yyls + yytop;
        if (yylen)
            yyval = yyvsp[1 - yylen];
        else
            memset(&yyval, 0, sizeof(yyval));
        YYLLOC_DEFAULT(yyloc, (yylsp - yylen), yylen);
        switch (yyn)
        {
@ACTIONS@
            default: break;
        }
        yytop -= yylen;
        yylen = 0;
        {
            int nt = yyr1[yyn], from = yyss[yytop].state, i = yypgoto[nt] == YYNONE ? -1 : yypgoto[nt] + from;
            ++yytop;
            yyss[yytop].state = i >= 0 && i < YYNGOTO && yygcheck[i] == from ? yygoto[i] : yydefgoto[nt];
            yyss[yytop].sym = YYNTOKENS + nt;
            yyvs[yytop] = yyval;
            yyls[yytop] = yyloc;
        }
    }

yyacceptlab:
    yyresult = 0;
    goto yyreturnlab;
yyabortlab:
    yyresult = 1;
    goto yyreturnlab;
yyexhaustedlab:
    yyresult = 2;
    yyerror(&yylloc@ARGS@, "memory exhausted");
yyreturnlab:
    if (yyss && yyvs && yyls)
    {
        if (yychar != YYEMPTY)
            yydestruct(yysym, &yylval, &yylloc@ARGS@);
        for (yytop -= yylen; yytop > 0; --yytop) /* the symbols of a rule whose action gave up belong to that action */
            yydestruct(yyss[yytop].sym, &yyvs[yytop], &yyls[yytop]@ARGS@);
    }
    free(yyss);
    free(yyvs);
    free(yyls);
    return yyresult;
}
'''


def yacc(src, out_c, out_h):
    g = grammar(src)
    prods, terms, nts, go, red = lalr(g)
    N = {x: i for i, x in enumerate(nts)}
    T = {x: i for i, x in enumerate(terms)}
    pre = g['define']['api.prefix'].strip('{}')
    guard = pre.upper()
    name = lambda x: re.search(r'(\w+)\s*$', x)[1]
    tag = g['tag']

    def expand(code, lhs, rhs, n):
        def one(m):
            if m[0][0] in '"\'/':
                return m[0]
            what, t, k = m[1], m[2], m[3]
            if what == '@':
                return '(yyloc)' if k == '$' else '(yylsp[%d])' % (int(k) - n)
            t = t or tag.get(lhs if k == '$' else rhs[int(k) - 1])
            if not t:
                raise SystemExit('%s: $%s has no type in %s' % (src, k, lhs))
            return '(yyval.%s)' % t if k == '$' else '(yyvsp[%d].%s)' % (int(k) - n, t)
        return re.sub(r'"(?:[^"\\]|\\.)*"|\'(?:[^\'\\]|\\.)\'|/\*.*?\*/|([$@])(?:<(\w+)>)?(\$|\d+)', one, code, flags=re.S)

    parent = {}                                 # the rule around each mid-rule action, for the types of its $n
    for p in prods:
        for x in p[1]:
            if x.startswith('$@'):
                parent[x] = p[1]
    acts = []
    for k, (lhs, rhs, act, n) in enumerate(prods):
        if act is not None:
            acts.append('            case %d: /* %s: %s */\n{%s}\n                break;' % (k, lhs, ' '.join(rhs).replace('*/', '* /').replace('/*', '/ *'), expand(act, lhs, parent.get(lhs, rhs), n)))
    destr = []
    everything = terms + nts
    for code, where in g['destr']:
        named = {x for w in where for x in ([w] if w[0] != '<' else [y for y in everything if tag.get(y) == w[1:-1]])}
        exact = {x for c, ws in g['destr'] for x in ws if x[0] != '<'}
        for x in everything:
            if x in named and (x in where or x not in exact):
                body = code.replace('$$', '((*yyvaluep).%s)' % tag[x])
                destr.append('        case %d: /* %s */ {%s} break;' % (everything.index(x), x, body))

    rows, default = [], []
    for s in range(len(go)):
        count = collections.Counter(red[s].values())
        d = min((k for k in count if count[k] == max(count.values())), default=0)
        row = {T[t]: q + 1 for t, q in go[s].items() if t in T}
        row.update({T[t]: -k for t, k in red[s].items() if k != d})
        rows.append(row)
        default.append(d)
    pact, table, check = pack(rows)
    cols, defgoto = [], []
    for x in nts:
        col = {s: go[s][x] for s in range(len(go)) if x in go[s]}
        d = collections.Counter(col.values()).most_common(1)[0][0] if col else 0
        defgoto.append(d)
        cols.append({s: q for s, q in col.items() if q != d})
    pgoto, gtable, gcheck = pack(cols)
    NONE = -32768
    code, trans = {}, [2] * 256
    for t in terms[3:]:
        if t[0] == "'":
            trans[ord(eval(t))] = T[t]
        else:
            code[t] = 258 + len(code)
    full = trans + [1, 2] + [T[t] for t in code]
    alias = {v: k for k, v in g['alias'].items()}
    names = ['"end of file"', '"error"', '"invalid token"'] + [alias.get(t) or '"%s"' % t.replace('\\', '\\\\').replace('"', '\\"') for t in terms[3:]]
    ps = ', '.join(g['params'])
    args = ''.join(', ' + name(x) for x in g['params'])
    with open(out_h, 'w', newline='\n', encoding='utf-8') as f:
        f.write('/* Made from %s by build_vkd3d_gen.py. */\n#ifndef %s_TAB_H\n#define %s_TAB_H\n%s\n' % (os.path.basename(src), guard, guard, g['code']['requires']))
        f.write('enum %stokentype\n{\n%s\n};\n' % (pre, '\n'.join('    %s = %d,' % x for x in code.items())))
        f.write('union %sSTYPE\n{%s};\ntypedef union %sSTYPE %sSTYPE;\n' % (guard, g['union'], guard, guard))
        f.write('int %sparse(%s);\n%s\n#endif\n' % (pre, ps, g['code']['provides']))
    fill = {'@P@': guard, '@p@': pre, '@PARMS@': ', ' + ps, '@PARSEPARMS@': ps, '@ARGS@': args, '@LEX@': ''.join(', ' + name(x) for x in g['lex']),
            '@VOIDS@': ''.join(' (void)%s;' % name(x) for x in g['params']), '@DESTR@': '\n'.join(destr), '@ACTIONS@': '\n'.join(acts)}

    def sub(t):
        return re.sub('|'.join(fill), lambda m: fill[m[0]], t)
    with open(out_c, 'w', newline='\n', encoding='utf-8') as f:
        f.write('/* Made from %s by build_vkd3d_gen.py. */\n%s#include "%s"\n%s\n' % (os.path.basename(src), sub(PARSER), os.path.basename(out_h), g['code']['']))
        f.write('enum { YYNONE = %d, YYNTOKENS = %d, YYNTRANSLATE = %d, YYNTABLE = %d, YYNGOTO = %d };\n' % (NONE, len(terms), len(full), len(table), len(gtable)))
        f.write('static const char *const yytname[] = {%s};\n' % ', '.join(names))
        for n, v in (('yytranslate', full), ('yypact', [NONE if x is None else x for x in pact]), ('yydefact', default), ('yytable', table), ('yycheck', check),
                     ('yyr1', [N[p[0]] for p in prods]), ('yyr2', [len(p[1]) for p in prods]), ('yypgoto', [NONE if x is None else x for x in pgoto]),
                     ('yydefgoto', defgoto), ('yygoto', gtable), ('yygcheck', gcheck)):
            f.write(array(n, v) + '\n')
        f.write(sub(DRIVER))


# ---------------------------------------------------------------- lexer
class Nfa:
    def __init__(self):
        self.eps, self.edge = [], []

    def new(self):
        self.eps.append([])
        self.edge.append([])
        return len(self.eps) - 1

    def parse(self, s, defs):
        """Pattern to (first state, last state, length of trailing context or 0)."""
        self.s, self.i, self.defs, self.fold, self.trail = s, 0, defs, False, 0
        r = self.alt()
        if self.i < len(s):
            raise SystemExit('pattern %r stops at %d' % (s, self.i))
        return r + (self.trail,)

    def alt(self):
        a, b = self.seq()
        while self.i < len(self.s) and self.s[self.i] == '|':
            self.i += 1
            c, d = self.seq()
            x, y = self.new(), self.new()
            self.eps[x] += [a, c]
            self.eps[b].append(y)
            self.eps[d].append(y)
            a, b = x, y
        return a, b

    def seq(self):
        a = b = self.new()
        while self.i < len(self.s) and self.s[self.i] not in '|)':
            if self.s[self.i] == '/':
                rest = self.s[self.i + 1:]
                if not re.fullmatch(r'\\?.', rest):
                    raise SystemExit('only a single character may follow /')
                self.i, self.trail = self.i + 1, 1
                continue
            c, d = self.repeat()
            self.eps[b].append(c)
            b = d
        return a, b

    def repeat(self):
        at = self.i
        a, b = self.atom()
        while self.i < len(self.s) and (self.s[self.i] in '*+?' or re.match(r'\{\d', self.s[self.i:])):
            c = self.s[self.i]
            x, y = self.new(), self.new()
            if c == '{':
                m = re.match(r'\{(\d+),(\d+)\}', self.s[self.i:])
                end = self.i + m.end()
                first = cur = self.new()
                for k in range(int(m[2])):
                    self.i = at
                    c1, d1 = self.atom()
                    if k >= int(m[1]):
                        self.eps[cur].append(y)
                    self.eps[cur].append(c1)
                    cur = d1
                self.eps[cur].append(y)
                self.i = end
                a, b = first, y
                continue
            self.i += 1
            self.eps[x].append(a)
            self.eps[b].append(y)
            if c in '*?':
                self.eps[x].append(y)
            if c in '*+':
                self.eps[b].append(a)
            a, b = x, y
        return a, b

    def chars(self, cs):
        if self.fold:
            cs = {x for c in cs for x in (ord(chr(c).lower()), ord(chr(c).upper())) if x < 256}
        a, b = self.new(), self.new()
        self.edge[a].append((frozenset(cs), b))
        return a, b

    def escape(self):
        c = self.s[self.i + 1]
        self.i += 2
        return ord({'n': '\n', 't': '\t', 'r': '\r', 'f': '\f', 'v': '\v'}.get(c, c))

    def atom(self):
        s, c = self.s, self.s[self.i]
        if c == '(':
            fold = self.fold
            self.i += 1
            if s.startswith('?i:', self.i):
                self.i += 3
                self.fold = True
            r = self.alt()
            assert s[self.i] == ')'
            self.i += 1
            self.fold = fold
            return r
        if c == '{':
            e = s.index('}', self.i)
            keep = self.s, e + 1
            self.s, self.i = '(' + self.defs[s[self.i + 1:e]] + ')', 0
            r = self.atom()
            self.s, self.i = keep
            return r
        if c == '"':
            a = b = self.new()
            self.i += 1
            while s[self.i] != '"':
                if s[self.i] == '\\':
                    x = self.escape()
                else:
                    x = ord(s[self.i])
                    self.i += 1
                p, q = self.chars({x})
                self.eps[b].append(p)
                b = q
            self.i += 1
            return a, b
        if c == '[':
            self.i += 1
            neg = s[self.i] == '^'
            self.i += neg
            cs, first = set(), True
            while first or s[self.i] != ']':
                first = False
                if s[self.i] == '\\':
                    x = self.escape()
                else:
                    x = ord(s[self.i])
                    self.i += 1
                y = x
                if s[self.i] == '-' and s[self.i + 1] != ']':
                    self.i += 1
                    if s[self.i] == '\\':
                        y = self.escape()
                    else:
                        y = ord(s[self.i])
                        self.i += 1
                cs |= set(range(x, y + 1))
            self.i += 1
            return self.chars(set(range(256)) - cs if neg else cs)
        if c == '\\':
            return self.chars({self.escape()})
        self.i += 1
        return self.chars(set(range(256)) - {10} if c == '.' else {ord(c)})


LEXER = r'''
typedef struct yy_buffer { char *base; size_t size, pos; } *YY_BUFFER_STATE;
struct yyguts_t
{
    YY_EXTRA_TYPE extra;
    YYSTYPE *lval;
    YYLTYPE *lloc;
    YY_BUFFER_STATE buffer;
    char *text, *held, hold;    /* the character after the token is replaced by a zero until the next call */
    int leng, start, stack[64], depth;
};
#define YYG ((struct yyguts_t *)yyscanner)
#define yytext (YYG->text)
#define yyleng (YYG->leng)
#define yylval (YYG->lval)
#define yylloc (YYG->lloc)
#define yyextra (YYG->extra)
#define BEGIN(s) (YYG->start = (s))
#define YY_START (YYG->start)
#define yyterminate() return 0
#define YY_UNUSED __attribute__((unused))

YY_UNUSED static YY_EXTRA_TYPE yyget_extra(yyscan_t yyscanner) { return YYG->extra; }
YY_UNUSED static YYLTYPE *yyget_lloc(yyscan_t yyscanner) { return YYG->lloc; }
YY_UNUSED static char *yyget_text(yyscan_t yyscanner) { return YYG->text; }
YY_UNUSED static int yyget_leng(yyscan_t yyscanner) { return YYG->leng; }

static void yy_unhold(yyscan_t yyscanner)
{
    if (YYG->held)
        *YYG->held = YYG->hold;
    YYG->held = NULL;
}
static void yy_hold(yyscan_t yyscanner, char *text, int leng)
{
    yy_unhold(yyscanner);
    YYG->text = text;
    YYG->leng = leng;
    YYG->held = text + leng;
    YYG->hold = *YYG->held;
    *YYG->held = 0;
    YYG->buffer->pos = YYG->held - YYG->buffer->base;
}
#define yyless(n) yy_hold(yyscanner, yytext, (n))

YY_UNUSED static void yy_push_state(int s, yyscan_t yyscanner)
{
    if (YYG->depth == 64) abort();
    YYG->stack[YYG->depth++] = YYG->start;
    YYG->start = s;
}
YY_UNUSED static void yy_pop_state(yyscan_t yyscanner)
{
    if (!YYG->depth) abort();
    YYG->start = YYG->stack[--YYG->depth];
}
static void yy_switch_to_buffer(YY_BUFFER_STATE b, yyscan_t yyscanner)
{
    if (YYG->buffer == b) return;
    yy_unhold(yyscanner);
    YYG->buffer = b;
    YYG->text = b->base + b->pos;
}
static YY_BUFFER_STATE yy_scan_bytes(const char *bytes, size_t size, yyscan_t yyscanner)
{
    YY_BUFFER_STATE b = malloc(sizeof(*b));
    if (!b || !(b->base = malloc(size + 2))) abort();
    memcpy(b->base, bytes, size);
    b->base[size] = b->base[size + 1] = 0;
    b->size = size;
    b->pos = 0;
    yy_switch_to_buffer(b, yyscanner);
    return b;
}
static void yy_delete_buffer(YY_BUFFER_STATE b, yyscan_t yyscanner)
{
    if (!b) return;
    if (YYG->buffer == b)
    {
        YYG->buffer = NULL;
        YYG->held = NULL;
        YYG->text = (char *)"";
        YYG->leng = 0;
    }
    free(b->base);
    free(b);
}
static int yylex_init_extra(YY_EXTRA_TYPE extra, yyscan_t *scanner)
{
    struct yyguts_t *g = calloc(1, sizeof(*g));
    if (!g) abort();
    g->extra = extra;
    g->text = (char *)"";
    *scanner = g;
    return 0;
}
static int yylex_destroy(yyscan_t yyscanner)
{
    yy_delete_buffer(YYG->buffer, yyscanner);
    free(yyscanner);
    return 0;
}

#ifndef YY_DECL
#define YY_DECL int yylex(YYSTYPE *yylval_param, YYLTYPE *yylloc_param, yyscan_t yyscanner)
#endif

YY_DECL
{
    YYG->lval = yylval_param;
    YYG->lloc = yylloc_param;
    for (;;)
    {
        YY_BUFFER_STATE b = YYG->buffer;
        size_t p, end = 0;
        int state, act = 0;

        yy_unhold(yyscanner);
        p = b->pos;
        if (p == b->size)
        {
            yy_hold(yyscanner, b->base + p, 0);
            switch (YYG->start)
            {
@EOF@
                default: yyterminate();
            }
            continue;
        }
        state = yy_first[2 * YYG->start + (!p || b->base[p - 1] == '\n')];
        for (;;)
        {
            int c;
            if (yy_accept[state])
            {
                act = yy_accept[state];
                end = p;
            }
            if (p == b->size)
                break;
            c = yy_class[(unsigned char)b->base[p]];
            while (state && yy_check[yy_base[state] + c] != state)
                state = yy_default[state];
            if (!state || !(state = yy_next[yy_base[state] + c]))
                break;
            ++p;
        }
        end -= yy_trail[act];
        yy_hold(yyscanner, b->base + b->pos, end - b->pos);
#ifdef YY_USER_ACTION
        YY_USER_ACTION
#endif
        switch (act)
        {
@ACTIONS@
            default: abort();                   /* the generator checked that something always matches */
        }
    }
}
'''


def lex(src, out):
    s = open(src, encoding='utf-8').read()
    head, rules, tail = re.split(r'^%%[ \t]*\n', s, maxsplit=2, flags=re.M)
    top, code, defs, opts, conds = '', '', {}, {}, {'INITIAL': False}
    lines = head.split('\n')
    i = 0
    if lines[0].startswith('/*'):
        while '*/' not in lines[i]:
            i += 1
        i += 1
    while i < len(lines):
        l = lines[i]
        i += 1
        if l.startswith('%top{') or l.startswith('%{'):
            stop, body = '}' if l[1] == 't' else '%}', []
            while lines[i] != stop:
                body.append(lines[i])
                i += 1
            i += 1
            if l[1] == 't':
                top += '\n'.join(body) + '\n'
            else:
                code += '\n'.join(body) + '\n'
        elif l.startswith('%option'):
            for k, v in re.findall(r'([\w-]+)(?:="([^"]*)")?', l[7:]):
                opts[k] = v
        elif l[:2] in ('%x', '%s'):
            for x in l[2:].split():
                conds[x] = l[1] == 'x'
        elif re.match(r'[A-Za-z_]', l):
            k, v = l.split(None, 1)
            defs[k] = v.strip()
        elif l.strip() and not l[0].isspace():
            raise SystemExit('%s: %r' % (src, l))
    names = list(conds)
    nfa, starts, accept = Nfa(), {(c, b): [] for c in range(len(names)) for b in (0, 1)}, {}
    actions, eofs = [], []
    i, pending = 0, []
    while i < len(rules):
        if rules[i] in ' \t\n':                 # indented comment or empty line
            i = rules.index('\n', i) + 1
            continue
        m = re.match(r'<([\w,]+)>', rules[i:])
        where = m[1].split(',') if m else [c for c in names if not conds[c]]
        i += m.end() if m else 0
        if rules.startswith('<<EOF>>', i):
            pat, j = None, i + 7
        else:
            j, q, cls = i, False, False         # the pattern ends at the first blank outside quotes and classes
            while q or cls or not rules[j].isspace():
                c = rules[j]
                if c == '\\':
                    j += 1
                elif c == '"' and not cls:
                    q = not q
                elif c == '[' and not q and not cls:
                    cls = True
                    j += rules[j + 1] == '^'
                    j += rules[j + 1] == ']'
                elif c == ']' and cls:
                    cls = False
                j += 1
            pat = rules[i:j]
        while rules[j] in ' \t':
            j += 1
        pending.append((where, pat))
        if rules[j] == '|':
            i = rules.index('\n', j) + 1
            continue
        assert rules[j] == '{', rules[j:j + 30]
        e = block(rules, j)
        body = rules[j:e]
        i = rules.index('\n', e) + 1
        k = None
        for where, pat in pending:
            ids = [names.index(c) for c in where]
            if pat is None:
                eofs.append('%s\n%s\n                break;' % ('\n'.join('                case %d:' % c for c in ids), body))
                continue
            if k is None:
                actions.append(body)
            k = len(actions)
            bol = pat[0] == '^'
            a, b, t = nfa.parse(pat[bol:], defs)
            accept[b] = (len(accept) + 1, k, t)
            for c in ids:
                for x in (1,) if bol else (0, 1):
                    starts[c, x].append(a)
        pending = []
    # subset construction over classes of equivalent bytes
    sets = {cs for e in nfa.edge for cs, _ in e}
    sig, cls = {}, []
    order = sorted(sets, key=sorted)
    for b in range(256):
        cls.append(sig.setdefault(tuple(b in cs for cs in order), len(sig)))
    rep = {c: b for b, c in reversed(list(enumerate(cls)))}

    def close(st):
        st, todo = set(st), list(st)
        while todo:
            for y in nfa.eps[todo.pop()]:
                if y not in st:
                    st.add(y)
                    todo.append(y)
        return frozenset(st)
    index, dfa, rows, acc = {}, [None], [[0] * len(sig)], [None]

    def state(st):
        if not st:
            return 0
        if st not in index:
            index[st] = len(dfa)
            dfa.append(st)
        return index[st]
    first = [state(close(starts[c, b])) for c in range(len(names)) for b in (0, 1)]
    n = 1
    while n < len(dfa):
        st = dfa[n]
        rows.append([state(close({y for x in st for cs, y in nfa.edge[x] if rep[c] in cs})) for c in range(len(sig))])
        acc.append(min((accept[x] for x in st if x in accept), default=None))
        n += 1
    for c in range(len(names)):                 # every byte must start some token in every condition
        for b in (0, 1):
            assert all(acc[q] or any(rows[q]) for q in rows[first[2 * c + b]]), names[c]
            assert all(rows[first[2 * c + b]]) or names[c] == 'ERROR', names[c]
    # merge equal states
    group = [(a and (a[1], a[2])) for a in acc]
    while True:
        key = [(group[q], tuple(group[x] for x in rows[q])) for q in range(len(rows))]
        ids = {}
        new = [ids.setdefault(k, len(ids)) for k in key]
        if len(ids) == len(set(group)):
            break
        group = new
    pick = {}
    for q, x in enumerate(new):
        pick.setdefault(x, q)
    rows = [[new[y] for y in rows[pick[x]]] for x in range(len(ids))]
    acc = [acc[pick[x]] for x in range(len(ids))]
    first = [new[q] for q in first]
    # each row stores its differences from a similar earlier one; state 0 is "no match"
    default, sparse = [0] * len(rows), [dict() for _ in rows]
    depth = [0] * len(rows)
    for q in range(1, len(rows)):
        best, d = sum(1 for x in rows[q] if x), 0
        for r in range(1, q):
            if depth[r] < 4:
                diff = sum(1 for x, y in zip(rows[q], rows[r]) if x != y)
                if diff < best:
                    best, d = diff, r
        default[q], depth[q] = d, depth[d] + 1 if d else 0
        ref = rows[d] if d else [0] * len(sig)
        sparse[q] = {c: x for c, x in enumerate(rows[q]) if x != ref[c]}
    base, nxt, check, free = [0] * len(rows), {}, {}, 0
    for q in sorted(range(1, len(rows)), key=lambda q: -len(sparse[q])):
        d = 0
        while any(d + c in nxt for c in sparse[q]):
            d += 1
        base[q] = d
        for c, x in sparse[q].items():
            nxt[d + c], check[d + c] = x, q
    size = max(nxt) + len(sig) + 1
    trails = [0] * (len(actions) + 1)
    for a in acc:
        if a:
            assert trails[a[1]] in (0, a[2])
            trails[a[1]] = a[2]
    print('%d rules, %d states, %d character classes, %d table entries' % (len(accept), len(rows), len(sig), size))
    pre = opts['prefix']
    body = LEXER.replace('@EOF@', '\n'.join(eofs)).replace('@ACTIONS@', '\n'.join('            case %d:\n%s\n                break;' % (k + 1, a) for k, a in enumerate(actions)))
    with open(out, 'w', newline='\n', encoding='utf-8') as f:
        f.write('/* Made from %s by build_vkd3d_gen.py. */\n%s#include <stdlib.h>\n#include <string.h>\ntypedef void *yyscan_t;\n#define yylex %slex\n#define YY_EXTRA_TYPE %s\n' %
                (os.path.basename(src), top, pre, opts['extra-type']))
        f.write(code + '\n'.join('#define %s %d' % (c, k) for k, c in enumerate(names)) + '\n')
        for n_, v in (('yy_class', cls), ('yy_first', first), ('yy_accept', [a[1] if a else 0 for a in acc]), ('yy_trail', trails), ('yy_default', default), ('yy_base', base),
                      ('yy_next', [nxt.get(k, 0) for k in range(size)]), ('yy_check', [check.get(k, 0) for k in range(size)])):
            f.write(array(n_, v) + '\n')
        f.write(body + tail)


if __name__ == '__main__':
    if sys.argv[1] == 'y':
        yacc(*sys.argv[2:5])
    else:
        lex(*sys.argv[2:4])
