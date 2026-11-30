// rpm keeps one row per package in the Packages table, holding the
// package's header blob, plus index tables (Name, Providename, ...) that map
// a key to the header number (hnum) of the packages that have it.
package rpmdb

import (
	"encoding/binary"
	"errors"
	"slices"
	"strings"
)

// Path is where Fedora keeps the rpmdb (rpm's %_dbpath since Fedora 36).
const Path = "/usr/lib/sysimage/rpm/rpmdb.sqlite"

// DB is an open rpmdb.
type DB struct {
	sql    *sqliteDB
	tables map[string]uint32 // table name -> b-tree root page
}

// Open opens the rpmdb at path read-only.
func Open(path string) (*DB, error) {
	sql, err := openSQLite(path)
	if err != nil {
		return nil, err
	}
	tables, err := sql.tables()
	if err == nil && tables["Packages"] == 0 {
		err = errors.New("rpmdb: no Packages table")
	}
	if err != nil {
		sql.close()
		return nil, err
	}
	return &DB{sql: sql, tables: tables}, nil
}

// Close closes the database file.
func (db *DB) Close() error { return db.sql.close() }

// Find returns the header numbers of the packages with a key in the index
// table (Name, Providename, ...) for which match returns true.
func (db *DB) Find(table string, match func(key string) bool) ([]uint32, error) {
	root, ok := db.tables[table]
	if !ok {
		return nil, errors.New("rpmdb: no table " + table)
	}
	var hnums []uint32
	var rerr error
	var cols []value
	err := db.sql.scan(root, func(_ int64, payload []byte) bool {
		var err error
		cols, err = record(cols, payload) // key, hnum, idx
		if err != nil || len(cols) < 2 {
			rerr = errSQLiteCorrupt
			return false
		}
		if match(string(cols[0].b)) && !slices.Contains(hnums, uint32(cols[1].i)) {
			hnums = append(hnums, uint32(cols[1].i))
		}
		return true
	})
	if err == nil {
		err = rerr
	}
	return hnums, err
}

// Package is an installed package, as read from its header.
type Package struct {
	Hnum                         uint32 // its row in the Packages table
	Name, Version, Release, Arch string
	Epoch                        uint32 // 0 when the package has none
	Summary, Description         string
	URL, License, Vendor         string
	SourceRPM                    string
	Size                         uint64 // installed size in bytes
	Provides                     []Dep
	// The dependencies autoremove follows: hard ones and the two strong
	// weak ones (Recommends; Supplements, its reverse).
	Requires, Recommends, Supplements []Dep
}

// Dep is a dependency: Name, and for versioned ones Flags (the comparison
// bits below) and Version.
type Dep struct {
	Name, Version string
	Flags         uint32
}

// Dependency flags in rpm headers: the version comparison, and the marker
// old packages used for strong weak dependencies.
const (
	Less    = 1 << 1
	Greater = 1 << 2
	Equal   = 1 << 3
	strong  = 1 << 27 // an old-style weak dependency that is a strong one
)

// Package reads the package with header number hnum.
func (db *DB) Package(hnum uint32) (*Package, error) {
	h, err := db.header(hnum)
	if err != nil {
		return nil, err
	}
	return readPackage(hnum, h), nil
}

// All reads every installed package, in header number order.
func (db *DB) All() ([]*Package, error) {
	var pkgs []*Package
	var rerr error
	err := db.sql.scan(db.tables["Packages"], func(rowid int64, payload []byte) bool {
		h, err := blobHeader(payload)
		if err != nil {
			rerr = err
			return false
		}
		pkgs = append(pkgs, readPackage(uint32(rowid), h))
		return true
	})
	if err == nil {
		err = rerr
	}
	return pkgs, err
}

// FileOwners returns, for each of paths, the header numbers of the
// packages that own the file. It finds candidates by base name in rpm's
// Basenames index, then checks the directory in their headers.
func (db *DB) FileOwners(paths []string) (map[string][]uint32, error) {
	byBase := map[string][]string{} // base name -> wanted paths
	for _, p := range paths {
		i := strings.LastIndexByte(p, '/')
		byBase[p[i+1:]] = append(byBase[p[i+1:]], p)
	}
	type file struct{ hnum, idx uint32 }
	var candidates []file
	root, ok := db.tables["Basenames"]
	if !ok {
		return nil, errors.New("rpmdb: no Basenames table")
	}
	var rerr error
	var cols []value
	err := db.sql.scan(root, func(_ int64, payload []byte) bool {
		var err error
		cols, err = record(cols, payload) // key, hnum, idx
		if err != nil || len(cols) < 3 {
			rerr = errSQLiteCorrupt
			return false
		}
		if _, ok := byBase[string(cols[0].b)]; ok {
			candidates = append(candidates, file{uint32(cols[1].i), uint32(cols[2].i)})
		}
		return true
	})
	if err == nil {
		err = rerr
	}
	if err != nil {
		return nil, err
	}

	owners := map[string][]uint32{}
	headers := map[uint32]header{}
	for _, c := range candidates {
		h, ok := headers[c.hnum]
		if !ok {
			if h, err = db.header(c.hnum); err != nil {
				return nil, err
			}
			headers[c.hnum] = h
		}
		bases, dirs, idx := h.strs(tagBasenames), h.strs(tagDirnames), h.nums(tagDirIndexes)
		if int(c.idx) >= len(bases) || int(c.idx) >= len(idx) || int(idx[c.idx]) >= len(dirs) {
			return nil, errSQLiteCorrupt
		}
		path := dirs[idx[c.idx]] + bases[c.idx]
		if slices.Contains(byBase[bases[c.idx]], path) && !slices.Contains(owners[path], c.hnum) {
			owners[path] = append(owners[path], c.hnum)
		}
	}
	return owners, nil
}

// header reads the header of the package with header number hnum.
func (db *DB) header(hnum uint32) (header, error) {
	payload, err := db.sql.lookup(db.tables["Packages"], int64(hnum))
	if err != nil {
		return header{}, err
	}
	return blobHeader(payload)
}

// blobHeader parses a Packages row: hnum (stored as NULL, it is the
// rowid), then the header blob.
func blobHeader(payload []byte) (header, error) {
	cols, err := record(nil, payload)
	if err != nil || len(cols) < 2 {
		return header{}, errSQLiteCorrupt
	}
	return parseHeader(cols[1].b)
}

// readPackage decodes the attributes btd uses from a header.
func readPackage(hnum uint32, h header) *Package {
	p := &Package{
		Hnum:        hnum,
		Name:        h.str(tagName),
		Version:     h.str(tagVersion),
		Release:     h.str(tagRelease),
		Arch:        h.str(tagArch),
		Summary:     h.str(tagSummary),
		Description: h.str(tagDescription),
		URL:         h.str(tagURL),
		License:     h.str(tagLicense),
		Vendor:      h.str(tagVendor),
		SourceRPM:   h.str(tagSourceRPM),
	}
	if e, ok := h.num(tagEpoch); ok {
		p.Epoch = uint32(e)
	}
	// LONGSIZE replaces SIZE for packages of 4 GiB and more.
	if size, ok := h.num(tagLongSize); ok {
		p.Size = size
	} else {
		p.Size, _ = h.num(tagSize)
	}

	p.Provides = h.deps(tagProvideName, tagProvideVersion, tagProvideFlags)
	p.Requires = h.deps(tagRequireName, tagRequireVersion, tagRequireFlags)
	// Packages built before rpm 4.12 have no weak dependency tags: their
	// strong weak dependencies are the old suggests and enhances marked
	// strong, which is how dnf5 reads them too.
	p.Recommends = h.deps(tagRecommendName, tagRecommendVersion, tagRecommendFlags)
	if _, _, _, ok := h.entry(tagRecommendName); !ok {
		p.Recommends = strongOnly(h.deps(tagOldSuggestsName, tagOldSuggestsVersion, tagOldSuggestsFlags))
	}
	p.Supplements = h.deps(tagSupplementName, tagSupplementVersion, tagSupplementFlags)
	if _, _, _, ok := h.entry(tagSupplementName); !ok {
		p.Supplements = strongOnly(h.deps(tagOldEnhancesName, tagOldEnhancesVersion, tagOldEnhancesFlags))
	}
	return p
}

func strongOnly(deps []Dep) []Dep {
	return slices.DeleteFunc(deps, func(d Dep) bool { return d.Flags&strong == 0 })
}

// Header tags btd reads: the number rpm gives each package attribute.
const (
	tagName           = 1000
	tagVersion        = 1001
	tagRelease        = 1002
	tagEpoch          = 1003
	tagSummary        = 1004
	tagDescription    = 1005
	tagSize           = 1009
	tagVendor         = 1011
	tagLicense        = 1014
	tagURL            = 1020
	tagArch           = 1022
	tagSourceRPM      = 1044
	tagProvideName    = 1047
	tagRequireFlags   = 1048
	tagRequireName    = 1049
	tagRequireVersion = 1050
	tagProvideFlags   = 1112
	tagProvideVersion = 1113
	tagDirIndexes     = 1116
	tagBasenames      = 1117
	tagDirnames       = 1118

	tagOldSuggestsName    = 1156
	tagOldSuggestsVersion = 1157
	tagOldSuggestsFlags   = 1158
	tagOldEnhancesName    = 1159
	tagOldEnhancesVersion = 1160
	tagOldEnhancesFlags   = 1161

	tagLongSize          = 5009
	tagRecommendName     = 5046
	tagRecommendVersion  = 5047
	tagRecommendFlags    = 5048
	tagSupplementName    = 5052
	tagSupplementVersion = 5053
	tagSupplementFlags   = 5054
)

// Header data types (rpmTagType).
const (
	typeInt8        = 2
	typeInt16       = 3
	typeInt32       = 4
	typeInt64       = 5
	typeString      = 6
	typeStringArray = 8
	typeI18NString  = 9
)

// header is an rpm header as stored in the rpmdb: entry count and data
// size, then 16-byte index entries (tag, type, offset, count), then the
// data they point into.
type header struct {
	index []byte
	data  []byte
}

func parseHeader(blob []byte) (header, error) {
	if len(blob) < 8 {
		return header{}, errSQLiteCorrupt
	}
	il, dl := int(binary.BigEndian.Uint32(blob)), int(binary.BigEndian.Uint32(blob[4:]))
	if il < 0 || dl < 0 || il > len(blob)/16 || 8+16*il+dl > len(blob) {
		return header{}, errSQLiteCorrupt
	}
	return header{index: blob[8 : 8+16*il], data: blob[8+16*il : 8+16*il+dl]}, nil
}

// deps reads a dependency triple of tags: names, versions and flags. A
// header whose three arrays differ in length is treated as having none.
func (h header) deps(nameTag, versionTag, flagsTag uint32) []Dep {
	names, versions, flags := h.strs(nameTag), h.strs(versionTag), h.nums(flagsTag)
	if len(names) != len(versions) || len(names) != len(flags) {
		return nil
	}
	deps := make([]Dep, len(names))
	for i := range names {
		deps[i] = Dep{Name: names[i], Version: versions[i], Flags: flags[i]}
	}
	return deps
}

// entry finds tag: its type, where its data starts and how many values.
func (h header) entry(tag uint32) (typ uint32, off, count int, ok bool) {
	for i := 0; i+16 <= len(h.index); i += 16 {
		if binary.BigEndian.Uint32(h.index[i:]) == tag {
			typ = binary.BigEndian.Uint32(h.index[i+4:])
			off = int(int32(binary.BigEndian.Uint32(h.index[i+8:])))
			count = int(binary.BigEndian.Uint32(h.index[i+12:]))
			return typ, off, count, off >= 0 && off <= len(h.data)
		}
	}
	return 0, 0, 0, false
}

// strs returns a string, string array or i18n string tag; i18n strings
// hold one translation per header locale, the first being the original.
func (h header) strs(tag uint32) []string {
	typ, off, count, ok := h.entry(tag)
	if !ok || (typ != typeString && typ != typeStringArray && typ != typeI18NString) {
		return nil
	}
	var out []string
	for range count {
		end := slices.Index(h.data[off:], 0)
		if end < 0 {
			break
		}
		out = append(out, string(h.data[off:off+end]))
		off += end + 1
	}
	return out
}

func (h header) str(tag uint32) string {
	if s := h.strs(tag); len(s) > 0 {
		return s[0]
	}
	return ""
}

// nums returns an integer tag of any width.
func (h header) nums(tag uint32) []uint32 {
	typ, off, count, ok := h.entry(tag)
	if !ok {
		return nil
	}
	var out []uint32
	for i := range count {
		switch typ {
		case typeInt8:
			if off+i < len(h.data) {
				out = append(out, uint32(h.data[off+i]))
			}
		case typeInt16:
			if off+2*i+2 <= len(h.data) {
				out = append(out, uint32(binary.BigEndian.Uint16(h.data[off+2*i:])))
			}
		case typeInt32:
			if off+4*i+4 <= len(h.data) {
				out = append(out, binary.BigEndian.Uint32(h.data[off+4*i:]))
			}
		}
	}
	return out
}

func (h header) num(tag uint32) (uint64, bool) {
	if typ, off, _, ok := h.entry(tag); ok && typ == typeInt64 && off+8 <= len(h.data) {
		return binary.BigEndian.Uint64(h.data[off:]), true
	}
	if n := h.nums(tag); len(n) > 0 {
		return uint64(n[0]), true
	}
	return 0, false
}
