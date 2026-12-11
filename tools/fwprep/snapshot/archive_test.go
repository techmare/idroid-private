// SPDX-License-Identifier: GPL-3.0-or-later
package snapshot

import (
	"archive/tar"
	"bytes"
	"crypto/rand"
	"os"
	"path/filepath"
	"testing"
)

func TestSnapshot(t *testing.T) {
	d := t.TempDir()
	src := filepath.Join(d, "src")
	must := func(err error) {
		if err != nil {
			t.Fatal(err)
		}
	}
	must(os.Mkdir(src, 0700))
	data := make([]byte, 2*chunk+79)
	rand.Read(data)
	must(os.WriteFile(filepath.Join(src, "app"), data, 0700))
	var buf bytes.Buffer
	must(Export(src, "phone/data", "secret", &buf))
	dst := filepath.Join(d, "out")
	must(Import(dst, "phone/data", "secret", bytes.NewReader(buf.Bytes())))
	clone := filepath.Join(d, "clone")
	must(Clone(dst, clone))
	must(os.WriteFile(filepath.Join(src, "app"), nil, 0600))
	for _, p := range []string{dst, clone} {
		got, err := os.ReadFile(filepath.Join(p, "app"))
		must(err)
		if !bytes.Equal(got, data) {
			t.Fatal("data changed")
		}
	}
	for _, test := range []struct {
		key, pw string
		n       int
	}{{"phone/data", "bad", 0}, {"watch/data", "secret", 0}, {"phone/data", "secret", 1}, {"phone/data", "secret", 20}, {"phone/data", "secret", 1000}} {
		if Import(filepath.Join(t.TempDir(), "new"), test.key, test.pw, bytes.NewReader(buf.Bytes()[:buf.Len()-test.n])) == nil {
			t.Fatal("accepted invalid archive")
		}
	}
}

func TestTamperedOrExtended(t *testing.T) {
	src := t.TempDir()
	var b bytes.Buffer
	if err := Export(src, "phone/data", "password", &b); err != nil {
		t.Fatal(err)
	}
	tampered := bytes.Clone(b.Bytes())
	tampered[22] ^= 1
	for _, bad := range [][]byte{tampered, append(bytes.Clone(b.Bytes()), 1)} {
		if err := Import(filepath.Join(t.TempDir(), "stage"), "phone/data", "password", bytes.NewReader(bad)); err == nil {
			t.Fatal("accepted modified backup")
		}
	}
}

func TestUnsafePaths(t *testing.T) {
	for _, name := range []string{"../escape", "/absolute", "alias/file", "file"} {
		var b bytes.Buffer
		w := tar.NewWriter(&b)
		for _, h := range []*tar.Header{{Name: ".", Typeflag: tar.TypeDir}, {Name: "alias", Typeflag: tar.TypeSymlink, Linkname: ".."}, {Name: "file", Typeflag: tar.TypeReg}, {Name: name, Typeflag: tar.TypeReg}} {
			if err := w.WriteHeader(h); err != nil {
				t.Fatal(err)
			}
		}
		w.Close()
		if unpack(filepath.Join(t.TempDir(), "stage"), &b) == nil {
			t.Fatal(name)
		}
	}
}
