package sack

import (
	"errors"
	"os"
	"os/exec"
	"slices"
	"strings"
	"testing"
)

func TestParseRich(t *testing.T) {
	// Rich dependencies print back as a canonical string to compare.
	var show func(d *dep) string
	show = func(d *dep) string {
		ops := map[int]string{relAND: "and", relOR: "or", relCOND: "if", relUNLESS: "unless",
			relELSE: "else", relWITH: "with", relWITHOUT: "without"}
		if d.rich() {
			return "(" + show(d.lhs) + " " + ops[d.flags] + " " + show(d.rhs) + ")"
		}
		if d.flags != 0 {
			return d.name + " " + map[int]string{relGT: ">", relEQ: "=", relLT: "<", relGT | relEQ: ">=", relLT | relEQ: "<="}[d.flags] + " " + d.evr
		}
		return d.name
	}
	for in, want := range map[string]string{
		"(a or b)":                               "(a or b)",
		"(a and b and c)":                        "(a and (b and c))",
		"(pkgconfig(gtk4) >= 0:4.2 or libfoo)":   "(pkgconfig(gtk4) >= 4.2 or libfoo)",
		"(a if b else c)":                        "(a if (b else c))",
		"((a or b) unless c)":                    "((a or b) unless c)",
		"(glibc-langpack-en if langpacks-en)":    "(glibc-langpack-en if langpacks-en)",
		"(python3.14dist(foo) < 2 with py(bar))": "(python3.14dist(foo) < 2 with py(bar))",
	} {
		d := parseRich(in)
		if d == nil {
			t.Errorf("parseRich(%q) = nil", in)
			continue
		}
		if got := show(d); got != want {
			t.Errorf("parseRich(%q) = %s, want %s", in, got, want)
		}
	}
	for _, bad := range []string{"(a or)", "(a and b or c)", "a or b", "(a", "()"} {
		if d := parseRich(bad); d != nil {
			t.Errorf("parseRich(%q) = %s, want nil", bad, show(d))
		}
	}
}

func TestMatchFlagsEVR(t *testing.T) {
	ge, lt, eq := relGT|relEQ, relLT, relEQ
	for _, tt := range []struct {
		pevr  string
		flags int
		evr   string
		want  bool
	}{
		{"1.0-1", ge, "1.0", true},  // a requirement without release matches any release
		{"1.0-1", lt, "1.0", false}, // ... so 1.0-1 is not below 1.0
		{"1.0-1", ge, "1.0-2", false},
		{"2:1.0", ge, "1:5", true},  // epochs first
		{"1.0", eq, "1:1.0", false}, // a missing epoch is 0
		{"0:1.0-1", eq, "1.0-1", true},
		{"1.0^git1", ge, "1.0", true},
	} {
		if got := matchFlagsEVR(relEQ, tt.pevr, tt.flags, tt.evr); got != tt.want {
			t.Errorf("provide = %s satisfies %d %s: %v, want %v", tt.pevr, tt.flags, tt.evr, got, tt.want)
		}
	}
}

// TestUnneededGraph runs the algorithm on a made-up system.
func TestUnneededGraph(t *testing.T) {
	plain := func(name string) *dep { return &dep{name: name} }
	ver := func(name string, flags int, evr string) *dep { return &dep{name: name, flags: flags, evr: evr} }
	pkg := func(name string) graphPkg { return graphPkg{name: name, provides: []*dep{plain(name)}} }

	pkgs := []graphPkg{
		pkg("app"),      // 0, user-installed
		pkg("lib"),      // 1, provides lib = 2.0-1
		pkg("tool"),     // 2, owns /usr/bin/tool
		pkg("plugin"),   // 3, needed if extra is installed
		pkg("extra"),    // 4, user-installed
		pkg("weak"),     // 5, recommended by app
		pkg("langpack"), // 6, supplements app with langpacks-en, not installed
		pkg("helper"),   // 7, supplements app
		pkg("orphan"),   // 8, nothing needs it
		pkg("oldlib"),   // 9, provides lib = 1.0-1, too old for app
		pkg("libdep"),   // 10, required by lib through a rich "or"
	}
	pkgs[0].requires = []*dep{ver("lib", relGT|relEQ, "2"), plain("/usr/bin/tool"), parseRich("(plugin if extra)")}
	pkgs[0].recommends = []*dep{plain("weak")}
	pkgs[1].provides = append(pkgs[1].provides, ver("lib", relEQ, "2.0-1"))
	pkgs[1].requires = []*dep{parseRich("(libdep or nothing-provides-this)")}
	pkgs[6].supplements = []*dep{parseRich("(app and langpacks-en)")}
	pkgs[7].supplements = []*dep{plain("app")}
	pkgs[9].provides = []*dep{plain("oldlib"), ver("lib", relEQ, "1.0-1")}

	g := &depGraph{pkgs: pkgs, fileOwners: map[string][]int{"/usr/bin/tool": {pkgID(2)}}}
	user := make([]bool, len(pkgs))
	user[0], user[4] = true, true

	got := g.unneeded(user)
	if want := []int{6, 8, 9}; !slices.Equal(got, want) {
		var names []string
		for _, i := range got {
			names = append(names, pkgs[i].name)
		}
		t.Errorf("unneeded = %v %q, want %v (langpack, orphan, oldlib)", got, names, want)
	}

	// extra is no longer user-installed, so it becomes unneeded; plugin
	// stays: the condition of "(plugin if extra)" holds while extra is
	// installed, needed or not, which is also how dnf5 decides.
	user[4] = false
	if got := g.unneeded(user); !slices.Equal(got, []int{4, 6, 8, 9}) {
		t.Errorf("without extra: unneeded = %v, want [4 6 8 9]", got)
	}
}

// TestUnneededMatchesDNF5 compares Unneeded with the packages dnf5 lists
// for autoremove on this system. It needs Fedora with dnf5.
func TestUnneededMatchesDNF5(t *testing.T) {
	if _, err := exec.LookPath("dnf5"); err != nil {
		t.Skip("dnf5 not found")
	}
	unneeded, err := Unneeded()
	if errors.Is(err, ErrUnsupported) {
		// In CI the system is set up for this test: skipping would hide a
		// regression.
		if os.Getenv("CI") != "" {
			t.Fatalf("btd leaves this system to dnf5: %v", err)
		}
		t.Skipf("btd leaves this system to dnf5: %v", err)
	}
	if err != nil {
		t.Fatal(err)
	}
	got := []string{}
	for _, p := range unneeded {
		got = append(got, p.NEVRA())
	}

	// `dnf5 list --autoremove` prints "name.arch  evr  repository" rows
	// under a heading; the heading has no dot in its first word.
	cmd := exec.CommandContext(t.Context(), "dnf5", "-q", "list", "--autoremove")
	cmd.Env = append(os.Environ(), "LC_ALL=C")
	out, err := cmd.Output()
	if err != nil {
		t.Fatalf("dnf5 list --autoremove: %v", err)
	}
	want := []string{}
	for line := range strings.Lines(string(out)) {
		f := strings.Fields(line)
		if len(f) < 2 || !strings.Contains(f[0], ".") {
			continue
		}
		i := strings.LastIndexByte(f[0], '.')
		want = append(want, f[0][:i]+"-"+f[1]+"."+f[0][i+1:])
	}
	slices.Sort(want)
	slices.Sort(got)
	if !slices.Equal(got, want) {
		t.Errorf("btd: %d unneeded, dnf5: %d\nonly btd:  %q\nonly dnf5: %q", len(got), len(want), minus(got, want), minus(want, got))
	}
	t.Logf("%d unneeded packages", len(got))
}

// minus returns the elements of a that are not in b.
func minus(a, b []string) []string {
	return slices.DeleteFunc(slices.Clone(a), func(s string) bool { return slices.Contains(b, s) })
}

// BenchmarkUnneeded times the whole computation on this system: reading
// the configuration, every rpmdb header and the file owners, then the
// dependency graph.
func BenchmarkUnneeded(b *testing.B) {
	if _, err := os.Stat("/usr/lib/sysimage/rpm/rpmdb.sqlite"); err != nil {
		b.Skip("no rpmdb")
	}
	for b.Loop() {
		if _, err := Unneeded(); err != nil {
			b.Fatal(err)
		}
	}
}
