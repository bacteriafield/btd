package sack

import (
	"errors"
	"os"
	"path/filepath"
	"slices"
	"strings"

	"github.com/bacteriafield/btd/pkg/rpmdb"
)

// This file answers `dnf5 autoremove` without running dnf5: which
// installed packages are no longer needed. Like dnf5, it only reads the
// rpmdb and dnf5's install reasons, no repository metadata.
//
// The answer is the installed packages that cannot be reached from the
// packages installed on purpose ("user-installed") by following, from
// every reached package:
//
//   - its Requires and Recommends, to every installed package that
//     provides them (a name, a versioned capability, or a file);
//   - rich dependencies such as "(a if b)" or "(a or b)", turned into
//     lists of alternatives first (see normalize);
//
// and by adding, until nothing changes, every package whose Supplements
// can be satisfied by the reached packages (the reverse weak dependency
// langpacks and plugins use).

// Unneeded returns the installed packages `dnf5 autoremove` would remove,
// sorted by NEVRA. ErrUnsupported means dnf5 has to decide.
func Unneeded() ([]Installed, error) {
	db, err := rpmdb.Open(rpmdb.Path)
	if err != nil {
		return nil, err
	}
	defer db.Close()
	// dnf5 reads its configuration even for autoremove; whatever makes the
	// fast path give up there (excludes, installroot...) applies here too.
	if _, err := loadConfig(db); err != nil {
		return nil, err
	}

	all, err := db.All()
	if err != nil {
		return nil, err
	}
	// gpg-pubkey entries are signing keys, not packages: leave them out.
	all = slices.DeleteFunc(all, func(p *rpmdb.Package) bool { return p.Name == "gpg-pubkey" })

	user, err := userInstalled(all)
	if err != nil {
		return nil, err
	}

	g := &depGraph{pkgs: make([]graphPkg, len(all))}
	var files []string
	for i, p := range all {
		gp, err := newGraphPkg(p)
		if err != nil {
			return nil, err
		}
		g.pkgs[i] = gp
		files = append(files, gp.fileDeps()...)
	}

	// File dependencies (Requires: /bin/sh) are also provided by the
	// packages that own the file: find the owners of every path a
	// dependency names, then map rpmdb header numbers to graph ids.
	slices.Sort(files)
	owners, err := db.FileOwners(slices.Compact(files))
	if err != nil {
		return nil, err
	}
	index := map[uint32]int{}
	for i, p := range all {
		index[p.Hnum] = pkgID(i)
	}
	g.fileOwners = map[string][]int{}
	for path, hnums := range owners {
		for _, h := range hnums {
			if id, ok := index[h]; ok {
				g.fileOwners[path] = append(g.fileOwners[path], id)
			}
		}
	}

	var out []Installed
	for _, i := range g.unneeded(user) {
		out = append(out, Installed{Package: all[i], EVR: installedEVR(all[i])})
	}
	slices.SortFunc(out, func(a, b Installed) int { return cmpNEVRA(a.Name, a.EVR, a.Arch, b.Name, b.EVR, b.Arch) })
	return out, nil
}

// userInstalled marks the packages installed on purpose: every package
// whose reason is not Dependency or Weak Dependency. The reason comes from
// packages.toml; a package of an installed group has the reason Group
// unless it has a stronger one; a package missing from packages.toml was
// installed outside dnf5 (External User), so it counts as user-installed.
func userInstalled(pkgs []*rpmdb.Package) ([]bool, error) {
	reasons, err := readState("packages.toml", "reason")
	if err != nil {
		return nil, err
	}
	groups, err := groupPackages()
	if err != nil {
		return nil, err
	}
	// The reasons dnf5 records, in increasing strength.
	rank := map[string]int{"": 0, "None": 0, "Clean": 1, "Weak Dependency": 2, "Dependency": 3, "External User": 4, "Group": 5, "User": 6}
	user := make([]bool, len(pkgs))
	for i, p := range pkgs {
		reason := reasons[p.Name+"."+p.Arch]
		r, ok := rank[reason]
		if !ok { // dnf5 fails on reasons it does not know
			return nil, ErrUnsupported
		}
		if r < rank["Group"] && groups[p.Name] {
			reason = "Group"
		}
		user[i] = reason != "Dependency" && reason != "Weak Dependency"
	}
	return user, nil
}

// groupPackages returns the names of the packages installed with a comps
// group, from dnf5's groups.toml:
//
//	[groups.editors]
//	packages = ["vim-enhanced", "nano"]
func groupPackages() (map[string]bool, error) {
	data, err := os.ReadFile(filepath.Join(stateDir, "groups.toml"))
	if errors.Is(err, os.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	names := map[string]bool{}
	text := string(data)
	for {
		_, rest, ok := strings.Cut(text, "packages = [")
		if !ok {
			return names, nil
		}
		list, after, ok := strings.Cut(rest, "]")
		if !ok {
			return nil, ErrUnsupported
		}
		parts := strings.Split(list, `"`)
		for i := 1; i < len(parts); i += 2 { // the quoted parts
			names[parts[i]] = true
		}
		text = after
	}
}

// Relation flags: version comparisons combine the first three bits (">="
// is relGT|relEQ); the others are operators joining two dependencies.
const (
	relGT        = 1
	relEQ        = 2
	relLT        = 4
	relAND       = 16
	relOR        = 17
	relWITH      = 18
	relNAMESPACE = 19
	relCOND      = 22
	relELSE      = 26
	relWITHOUT   = 28
	relUNLESS    = 29
)

// dep is a dependency: a plain capability name, a name with a version
// comparison (flags 1-7), or two dependencies joined by an operator (flags
// 16 and up; lhs and rhs). A namespace dependency is one nothing ever
// provides (see fixSupplement).
type dep struct {
	name     string
	evr      string // for version comparisons, without a "0:" epoch
	flags    int
	lhs, rhs *dep
}

func (d *dep) rich() bool { return d.flags >= 8 }

// fromRPM converts a dependency read from an rpm header: versions lose a
// zero epoch, and an unversioned "(...)" is a rich dependency. Rich
// dependencies that do not parse are dropped (nil), as dnf5 ignores them.
func fromRPM(r rpmdb.Dep) *dep {
	cmp := r.Flags & (rpmdb.Less | rpmdb.Equal | rpmdb.Greater)
	if cmp == 0 && strings.HasPrefix(r.Name, "(") {
		return parseRich(r.Name)
	}
	d := &dep{name: r.Name}
	if cmp != 0 {
		if r.Flags&rpmdb.Less != 0 {
			d.flags |= relLT
		}
		if r.Flags&rpmdb.Equal != 0 {
			d.flags |= relEQ
		}
		if r.Flags&rpmdb.Greater != 0 {
			d.flags |= relGT
		}
		d.evr = r.Version
		if len(d.evr) > 2 && d.evr[0] == '0' && d.evr[1] == ':' {
			d.evr = d.evr[2:]
		}
	}
	return d
}

// richOps are the rpm rich dependency operators.
var richOps = map[string]int{
	"and": relAND, "or": relOR, "if": relCOND, "unless": relUNLESS,
	"else": relELSE, "with": relWITH, "without": relWITHOUT,
}

// parseRich parses a rich dependency such as "(a >= 1 or (b if c))",
// returning nil if it is malformed.
func parseRich(s string) *dep {
	d, rest := parseRichDep(s, 0)
	if d == nil || rest != "" {
		return nil
	}
	return d
}

// parseRichDep parses one operand chain. chain is the operator of the
// chain being continued (0 at an opening parenthesis): "a and b and c" is
// fine, mixing operators needs parentheses, except "if/unless ... else".
func parseRichDep(p string, chain int) (d *dep, rest string) {
	if chain == 0 {
		if !strings.HasPrefix(p, "(") {
			return nil, p
		}
		p = p[1:]
	}
	p = strings.TrimLeft(p, " ")
	if strings.HasPrefix(p, ")") {
		return nil, p
	}
	if strings.HasPrefix(p, "(") {
		if d, p = parseRichDep(p, 0); d == nil {
			return nil, p
		}
	} else {
		n := skipNonWhite(p)
		if n == 0 {
			return nil, p
		}
		d = &dep{name: p[:n]}
		p = strings.TrimLeft(p[n:], " ")
		if p != "" {
			fl := 0
			for p != "" && strings.IndexByte("<=>", p[0]) >= 0 {
				switch p[0] {
				case '<':
					fl |= relLT
				case '=':
					fl |= relEQ
				case '>':
					fl |= relGT
				}
				p = p[1:]
			}
			if fl != 0 {
				p = strings.TrimLeft(p, " ")
				n := skipNonWhite(p)
				evr := p[:n]
				if len(evr) > 2 && evr[0] == '0' && evr[1] == ':' {
					evr = evr[2:]
				}
				if n == 0 {
					return nil, p
				}
				d.flags, d.evr = fl, evr
				p = p[n:]
			}
		}
	}
	p = strings.TrimLeft(p, " ")
	if p == "" {
		return nil, p
	}
	if p[0] == ')' {
		return d, p[1:]
	}
	word := p
	if i := strings.IndexByte(p, ' '); i >= 0 {
		word = p[:i]
	}
	op, ok := richOps[word]
	if !ok {
		return nil, p
	}
	if (chain == relCOND || chain == relUNLESS) && op == relELSE {
		chain = 0
	}
	if chain != 0 && op != chain {
		return nil, p
	}
	rhs, rest := parseRichDep(p[len(word):], op)
	if rhs == nil {
		return nil, rest
	}
	return &dep{flags: op, lhs: d, rhs: rhs}, rest
}

// skipNonWhite returns the length of the name at the start of p: up to a
// space, a comma, or a parenthesis it did not open.
func skipNonWhite(p string) int {
	depth := 0
	for i := 0; i < len(p); i++ {
		switch p[i] {
		case ' ', ',':
			return i
		case '(':
			depth++
		case ')':
			if depth == 0 {
				return i
			}
			depth--
		}
	}
	return len(p)
}

// fixSupplement rewrites old SUSE-style supplements the way dnf5 reads
// them: modalias(), filesystem() and language() become namespace
// dependencies, which nothing provides, and packageand(a:b) becomes
// "a and b".
func fixSupplement(d *dep) *dep {
	switch {
	case d == nil:
		return nil
	case d.flags == relAND || d.flags == relOR || d.flags == relCOND || d.flags == relUNLESS || d.flags == relELSE:
		return &dep{flags: d.flags, lhs: fixSupplement(d.lhs), rhs: fixSupplement(d.rhs)}
	case d.flags != 0:
		return d
	}
	n := d.name
	shaped := func(prefix string, min int) bool {
		return strings.HasPrefix(n, prefix) && len(n) > min && n[len(n)-1] == ')'
	}
	switch {
	case shaped("modalias(", 10), shaped("filesystem(", 12), shaped("language(", 10) && n[9] != ';':
		return &dep{flags: relNAMESPACE}
	case strings.HasPrefix(n, "packageand(") && len(n) > 12:
		var and *dep
		for name := range strings.SplitSeq(n[11:len(n)-1], ":") {
			if name == "" {
				continue
			}
			if and == nil {
				and = &dep{name: name}
			} else {
				and = &dep{flags: relAND, lhs: and, rhs: &dep{name: name}}
			}
		}
		if and != nil {
			return and
		}
	}
	return d
}

// graphPkg is an installed package as the dependency graph sees it.
type graphPkg struct {
	name                              string
	provides                          []*dep // names and versioned capabilities
	requires, recommends, supplements []*dep
}

// errSplitProvides: a "pkg:/path" provide (a SUSE convention) adds a
// supplement that depends on the installed packages in a way btd does not
// model, so dnf5 has to decide.
var errSplitProvides = errors.New("split provides: " + ErrUnsupported.Error())

func newGraphPkg(p *rpmdb.Package) (graphPkg, error) {
	g := graphPkg{name: p.Name}
	conv := func(in []rpmdb.Dep) []*dep {
		var out []*dep
		for _, r := range in {
			if d := fromRPM(r); d != nil {
				out = append(out, d)
			}
		}
		return out
	}
	g.provides = conv(p.Provides)
	for _, d := range g.provides {
		if i := strings.IndexByte(d.name, ':'); d.flags == 0 && i > 0 && i+1 < len(d.name) && d.name[i+1] == '/' {
			return g, errSplitProvides
		}
	}
	// Every package also provides its own "name = evr".
	g.provides = append(g.provides, &dep{name: p.Name, flags: relEQ, evr: installedEVR(p)})
	g.requires = conv(p.Requires)
	g.recommends = conv(p.Recommends)
	for _, d := range conv(p.Supplements) {
		g.supplements = append(g.supplements, fixSupplement(d))
	}
	return g, nil
}

// fileDeps lists the file paths the package's dependencies name.
func (g *graphPkg) fileDeps() []string {
	var files []string
	var walk func(d *dep)
	walk = func(d *dep) {
		switch {
		case d == nil:
		case d.rich():
			walk(d.lhs)
			walk(d.rhs)
		case strings.HasPrefix(d.name, "/"):
			files = append(files, d.name)
		}
	}
	for _, list := range [][]*dep{g.requires, g.recommends, g.supplements} {
		for _, d := range list {
			walk(d)
		}
	}
	return files
}

// Package ids in the graph start at 2. Id 1 stands for the system itself,
// which provides the rpmlib() capabilities no installed package provides.
// Negative ids are negated literals in normalized rich dependencies.
const systemID = 1

func pkgID(i int) int     { return i + 2 }
func pkgIndex(id int) int { return id - 2 }

// depGraph answers "who provides this" over the installed packages.
type depGraph struct {
	pkgs       []graphPkg
	fileOwners map[string][]int
	byName     map[string][]int // capability name -> packages providing it
	memo       map[dep][]int    // providers of plain and versioned deps
}

// unneeded starts from the user-installed packages, adds back what they
// require, recommend or are supplemented by, and returns the indexes of
// the packages never reached.
func (g *depGraph) unneeded(user []bool) []int {
	g.byName = map[string][]int{}
	g.memo = map[dep][]int{}
	for i := range g.pkgs {
		for _, d := range g.pkgs[i].provides {
			ids := g.byName[d.name]
			if len(ids) == 0 || ids[len(ids)-1] != pkgID(i) {
				g.byName[d.name] = append(ids, pkgID(i))
			}
		}
	}

	in := make([]bool, len(g.pkgs)+2) // "im": the packages kept
	in[systemID] = true
	var queue []int
	add := func(id int) {
		if !in[id] {
			in[id] = true
			queue = append(queue, id)
		}
	}
	for i, u := range user {
		if u {
			add(pkgID(i))
		}
	}

	for {
		for len(queue) > 0 {
			id := queue[0]
			queue = queue[1:]
			p := &g.pkgs[pkgIndex(id)]
			for _, list := range [][]*dep{p.requires, p.recommends} {
				for _, d := range list {
					g.addBack(id, d, add)
				}
			}
		}
		// Supplements pass: keep packages whose Supplements the kept
		// packages can satisfy, then follow their dependencies too.
		for i := range g.pkgs {
			if in[pkgID(i)] {
				continue
			}
			for _, d := range g.pkgs[i].supplements {
				if g.possible(d, in) {
					add(pkgID(i))
					break
				}
			}
		}
		if len(queue) == 0 {
			break
		}
	}

	var out []int
	for i := range g.pkgs {
		if !in[pkgID(i)] {
			out = append(out, i)
		}
	}
	return out
}

// addBack keeps what package id needs to satisfy dependency d.
func (g *depGraph) addBack(id int, d *dep, add func(int)) {
	if g.complex(d) {
		// A rich dependency: in its CNF form, every clause the package does
		// not satisfy itself keeps all its installed
		// alternatives. (A negated literal of an installed package never
		// satisfies a clause here: only installed packages are in the graph.)
		r, clauses := g.normalize(d, false)
		if r != -1 {
			return
		}
		for _, c := range clauses {
			if slices.Contains(c, id) {
				continue
			}
			for _, lit := range c {
				if lit > 0 && lit != id {
					add(lit)
				}
			}
		}
		return
	}
	provs := g.providers(d)
	if slices.Contains(provs, id) { // the package satisfies it itself
		return
	}
	for _, p := range provs {
		add(p)
	}
}

// complex reports dependencies that need normalizing: "and", "if" and
// "unless", or an "or" with one of those inside. A plain "or" is not
// complex: its providers are those of either side.
func (g *depGraph) complex(d *dep) bool {
	switch d.flags {
	case relAND, relCOND, relUNLESS:
		return true
	case relOR:
		return g.complex(d.lhs) || g.complex(d.rhs)
	}
	return false
}

// possible reports whether the kept packages can satisfy the supplement
// d. Conditionals ("if", "unless") always count as satisfiable.
func (g *depGraph) possible(d *dep, in []bool) bool {
	switch d.flags {
	case relCOND, relUNLESS:
		return true
	case relAND:
		return g.possible(d.lhs, in) && g.possible(d.rhs, in)
	case relOR:
		return g.possible(d.lhs, in) || g.possible(d.rhs, in)
	}
	for _, p := range g.providers(d) {
		if in[p] {
			return true
		}
	}
	return false
}

// providers returns the ids of the packages providing d, sorted.
func (g *depGraph) providers(d *dep) []int {
	switch d.flags {
	case relNAMESPACE, relELSE:
		return nil
	case relAND, relOR, relCOND, relUNLESS:
		// The best case: either side (an "if" assumes its condition).
		rhs := d.rhs
		if d.flags == relCOND || d.flags == relUNLESS {
			rhs = nil
			if d.rhs.flags == relELSE {
				rhs = d.rhs.rhs
			}
		}
		out := slices.Clone(g.providers(d.lhs))
		if rhs != nil {
			out = append(out, g.providers(rhs)...)
		}
		slices.Sort(out)
		return slices.Compact(out)
	case relWITH, relWITHOUT:
		rhs := g.providers(d.rhs)
		return slices.DeleteFunc(slices.Clone(g.providers(d.lhs)), func(p int) bool {
			return slices.Contains(rhs, p) != (d.flags == relWITH)
		})
	}

	key := dep{name: d.name, evr: d.evr, flags: d.flags}
	if out, ok := g.memo[key]; ok {
		return out
	}
	// Everything providing the name, plus, for paths, the file's owners.
	cands := slices.Clone(g.byName[d.name])
	if strings.HasPrefix(d.name, "/") {
		cands = append(cands, g.fileOwners[d.name]...)
		slices.Sort(cands)
		cands = slices.Compact(cands)
	}
	out := cands
	if d.flags != 0 {
		// Versioned: keep packages with a matching provide; an unversioned
		// provide of the name matches any version (rpm semantics).
		out = slices.DeleteFunc(cands, func(id int) bool {
			for _, pr := range g.pkgs[pkgIndex(id)].provides {
				if pr.name == d.name && (pr.flags == 0 || matchFlagsEVR(pr.flags, pr.evr, d.flags, d.evr)) {
					return false
				}
			}
			return true
		})
		if len(out) == 0 && strings.HasPrefix(d.name, "rpmlib(") {
			out = []int{systemID}
		}
	}
	g.memo[key] = out
	return out
}

// matchFlagsEVR reports whether a provide "name pflags pevr" satisfies a
// requirement "name flags evr" (same name).
func matchFlagsEVR(pflags int, pevr string, flags int, evr string) bool {
	switch {
	case pflags == 0 || flags == 0 || pflags >= 8 || flags >= 8:
		return false
	case flags == 7 || pflags == 7:
		return true // provides every version
	case pflags&flags&(relLT|relGT) != 0:
		return true // both point the same way
	}
	switch evrCmpMatchRelease(pevr, evr) {
	case -2:
		return pflags&relEQ != 0
	case -1:
		return flags&relLT != 0 || pflags&relGT != 0
	case 0:
		return flags&pflags&relEQ != 0
	case 1:
		return flags&relGT != 0 || pflags&relLT != 0
	case 2:
		return flags&relEQ != 0
	}
	return false
}

// evrCmpMatchRelease compares versions for dependency matching: a missing
// epoch is 0, and when only one side has a release they match on version
// alone, returning -2 (only b has one) or 2 (only a has one).
func evrCmpMatchRelease(a, b string) int {
	epoch := func(s string) (string, string, bool) {
		i := 0
		for i < len(s) && isDigit(s[i]) {
			i++
		}
		if i > 0 && i < len(s) && s[i] == ':' {
			return s[:i], s[i+1:], true
		}
		return "", s, false
	}
	ea, ra, okA := epoch(a)
	eb, rb, okB := epoch(b)
	switch {
	case okA && okB:
		if c := rpmvercmp(ea, eb); c != 0 {
			return c
		}
	case okA:
		if strings.TrimLeft(ea, "0") != "" {
			return 1
		}
	case okB:
		if strings.TrimLeft(eb, "0") != "" {
			return -1
		}
	}
	split := func(s string) (version, release string, has bool) {
		if i := strings.LastIndexByte(s, '-'); i >= 0 {
			// rpm treats an empty release ("foo = 4-") as a missing one.
			return s[:i], s[i+1:], i+1 < len(s)
		}
		return s, "", false
	}
	va, rla, hasA := split(ra)
	vb, rlb, hasB := split(rb)
	if c := rpmvercmp(va, vb); c != 0 {
		return c
	}
	switch {
	case hasA && hasB:
		return rpmvercmp(rla, rlb)
	case hasB:
		return -2
	case hasA:
		return 2
	}
	return 0
}

// normalize turns a rich dependency into clauses of package literals: in
// CNF, every clause needs one of its literals; in DNF (dnf set), one block
// needs all of its literals. A negative literal means "not installed". It
// returns 0 when d can never be satisfied, 1 when it always is, and -1
// with the clauses otherwise.
func (g *depGraph) normalize(d *dep, dnf bool) (result int, blocks [][]int) {
	if g.complex(d) {
		switch d.flags {
		case relCOND: // A if B = A or not B
			if d.rhs.flags == relELSE {
				return g.normalizeIfElse(d.lhs, d.rhs.lhs, d.rhs.rhs, dnf)
			}
			return g.normalizeOr(d.lhs, d.rhs, dnf, true)
		case relUNLESS: // A unless B = A and not B
			if d.rhs.flags == relELSE {
				return g.normalizeUnlessElse(d.lhs, d.rhs.lhs, d.rhs.rhs, dnf)
			}
			return g.normalizeAnd(d.lhs, d.rhs, dnf, true)
		case relOR:
			return g.normalizeOr(d.lhs, d.rhs, dnf, false)
		case relAND:
			return g.normalizeAnd(d.lhs, d.rhs, dnf, false)
		}
	}
	provs := g.providers(d)
	switch {
	case len(provs) == 0:
		return 0, nil
	case provs[0] == systemID:
		return 1, nil
	case dnf: // either provider alone does
		blocks := make([][]int, len(provs))
		for i, p := range provs {
			blocks[i] = []int{p}
		}
		return -1, blocks
	}
	return -1, [][]int{slices.Clone(provs)} // one clause: any provider
}

// normalizeOr is A or B; with invert, A or not B.
func (g *depGraph) normalizeOr(a, b *dep, dnf, invert bool) (result int, blocks [][]int) {
	r1, b1 := g.normalize(a, dnf)
	if r1 == 1 {
		return 1, nil
	}
	r2, b2 := g.normalize(b, dnf != invert)
	if invert {
		r2, b2 = invertBlocks(r2, b2)
	}
	switch {
	case r2 == 1:
		return 1, nil
	case r1 == 0:
		return r2, b2
	case r2 == 0:
		return r1, b1
	case !dnf:
		return distribute(b1, b2, dnf)
	}
	return -1, append(b1, b2...)
}

// normalizeAnd is A and B; with invert, A and not B.
func (g *depGraph) normalizeAnd(a, b *dep, dnf, invert bool) (result int, blocks [][]int) {
	r1, b1 := g.normalize(a, dnf)
	if r1 == 0 {
		return 0, nil
	}
	r2, b2 := g.normalize(b, dnf != invert)
	if invert {
		r2, b2 = invertBlocks(r2, b2)
	}
	switch {
	case r2 == 0:
		return 0, nil
	case r1 == 1:
		return r2, b2
	case r2 == 1:
		return r1, b1
	case dnf:
		return distribute(b1, b2, dnf)
	}
	return -1, append(b1, b2...)
}

// normalizeIfElse is A if B else C = (A or not B) and (B or C).
func (g *depGraph) normalizeIfElse(a, b, c *dep, dnf bool) (result int, blocks [][]int) {
	r1, b1 := g.normalizeOr(a, b, dnf, true)
	if r1 == 0 {
		return 0, nil
	}
	r2, b2 := g.normalizeOr(b, c, dnf, false)
	switch {
	case r2 == 0:
		return 0, nil
	case r1 == 1:
		return r2, b2
	case r2 == 1:
		return r1, b1
	case dnf:
		return distribute(b1, b2, dnf)
	}
	return -1, append(b1, b2...)
}

// normalizeUnlessElse is A unless B else C = (A and not B) or (B and C).
func (g *depGraph) normalizeUnlessElse(a, b, c *dep, dnf bool) (result int, blocks [][]int) {
	r1, b1 := g.normalizeAnd(a, b, dnf, true)
	if r1 == 1 {
		return 1, nil
	}
	r2, b2 := g.normalizeAnd(b, c, dnf, false)
	switch {
	case r2 == 1:
		return 1, nil
	case r1 == 0:
		return r2, b2
	case r2 == 0:
		return r1, b1
	case !dnf:
		return distribute(b1, b2, dnf)
	}
	return -1, append(b1, b2...)
}

// invertBlocks negates a normalized dependency, which also turns CNF into
// DNF and back. Blocks stay sorted.
func invertBlocks(r int, in [][]int) (result int, blocks [][]int) {
	switch r {
	case 0:
		return 1, nil
	case 1:
		return 0, nil
	}
	out := make([][]int, len(in))
	for i, b := range in {
		nb := make([]int, len(b))
		for j, lit := range b {
			nb[len(b)-1-j] = -lit
		}
		out[i] = nb
	}
	return -1, out
}

// distribute combines two block lists by the distributive law, merging
// every pair of blocks and dropping those holding both x and not x. No
// block left means false in DNF, true in CNF.
func distribute(b1, b2 [][]int, dnf bool) (result int, blocks [][]int) {
	var out [][]int
	for _, x := range b1 {
	next:
		for _, y := range b2 {
			merged := append(slices.Clone(x), y...)
			slices.Sort(merged)
			merged = slices.Compact(merged)
			for _, lit := range merged {
				if _, found := slices.BinarySearch(merged, -lit); found {
					continue next
				}
			}
			out = append(out, merged)
		}
	}
	if len(out) == 0 {
		if dnf {
			return 0, nil
		}
		return 1, nil
	}
	return -1, out
}
