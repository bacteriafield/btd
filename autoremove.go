package main

import (
	"fmt"

	"github.com/bacteriafield/btd/pkg/dnf"
	"github.com/bacteriafield/btd/pkg/sack"
	"github.com/bacteriafield/btd/pkg/settings"
)

// autoremove is `btd autoremove`: remove the packages that were installed
// as dependencies and that nothing needs anymore. btd works out the list
// itself; when it is empty, btd prints dnf5's "Nothing to do." without
// running dnf5 or asking for a password. Otherwise, and whenever options
// are given or btd cannot decide, dnf5 does the removal (and asks first).
func autoremove(cfg *settings.Configuration, args []string) int {
	if len(args) == 0 {
		pkgs, err := sack.Unneeded()
		switch {
		case err != nil:
			cfg.Debugf("running dnf5 autoremove: %v", err)
		case len(pkgs) == 0:
			fmt.Println(newDNF5Translator(detectLocale()).cli.Get("Nothing to do."))
			return 0
		default:
			for _, p := range pkgs {
				cfg.Debugf("no longer needed: %s", p.NEVRA())
			}
		}
	}
	return exitCode(dnf.Run(cfg, true, append([]string{"autoremove"}, args...)...))
}
