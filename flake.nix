{
  description = "Nitronic: a desktop built from a GNOME fork";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-26.11";

  outputs = { self, nixpkgs }:
    let
      inherit (nixpkgs) lib;
      system = "x86_64-linux";

      # Components: source in ./<name>, recipe in nix/pkgs/<name>.
      # Values are the nixpkgs names the recipes (started from nixpkgs 26.11) still
      # use for each other internally.
      components = {
        compositor = "mutter";
        shell = "gnome-shell";
        greeter = "gdm";
        session = "gnome-session";
        daemon = "gnome-settings-daemon";
        settings = "gnome-control-center";
        portal = "xdg-desktop-portal-gnome";
        settings-backend = null; # new in Nitronic, no nixpkgs name
        libnitronic = null; # new in Nitronic: shared definitions
      };

      nitronicFor = pkgs: lib.makeScope pkgs.newScope (self:
        lib.mapAttrs' (name: _:
          lib.nameValuePair (pkgName name) (self.callPackage ./nix/pkgs/${name}/package.nix { }))
          components
        # recipes ask for each other by these names
        // lib.mapAttrs' (name: upstream: lib.nameValuePair upstream self.${pkgName name})
          (lib.filterAttrs (_: upstream: upstream != null) components));

      # libnitronic keeps its library name; everything else is nitronic-<component>
      pkgName = name: if lib.hasPrefix "lib" name then name else "nitronic-${name}";

      pkgs = nixpkgs.legacyPackages.${system};
      nitronic = nitronicFor pkgs;
      packageNames = map pkgName (lib.attrNames components);
    in
    {
      # Nitronic's packages, built from the system's own nixpkgs
      overlays.default = final: prev: lib.getAttrs packageNames (nitronicFor final);

      packages.${system} = lib.getAttrs packageNames nitronic // {
        # The shell under ASan and UBSan, with its automation test modules in
        # lib/nitronic-shell/tests (the testing skill). Not built by CI.
        nitronic-shell-sanitized = nitronic.nitronic-shell.override { sanitize = true; };
        # A NixOS VM with the real greeter and session: sign-in, lock screen, USB
        # hotplug (the testing skill). Slow without KVM; not built by CI.
        vm-session-test = pkgs.testers.runNixOSTest
          (import ./nix/tests/vm-session.nix { nitronicModule = self.nixosModules.default; });
      };

      apps.${system} = {
        # Development loop: `nix run .#devkit` builds the shell from this checkout and runs
        # it in a window inside your current session (own session bus, nothing else touched).
        devkit = {
          type = "app";
          program = toString (pkgs.writeShellScript "nitronic-devkit" ''
            exec ${pkgs.dbus}/bin/dbus-run-session -- \
              ${nitronic.nitronic-shell}/bin/nitronic-shell --devkit "$@"
          '');
        };

        # `nix run .#waste-report` (as root, outside the sandbox): the waste check's runs
        # with bpftrace attached (nix/tests/waste.bt), for what the check's in-process
        # counters can't see: GLib's own sources, GIO's internal D-Bus calls, signals,
        # files by path. Prints where the report and bpftrace's windows are.
        waste-report = let
          script = pkgs.replaceVars ./nix/tests/waste.bt {
            glib = pkgs.glib.out;
            tests = "${nitronic.nitronic-shell.tests}/lib/nitronic-shell/tests";
          };
        in {
          type = "app";
          program = toString (pkgs.writeShellScript "nitronic-waste-report" ''
            [ "$(id -u)" = 0 ] || { echo "waste-report: bpftrace needs root"; exit 1; }
            ${self.checks.${system}.waste.env}
            runs=$(mktemp -d /tmp/waste.XXXXXX)
            ${pkgs.bpftrace}/bin/bpftrace -o $runs/bpftrace.txt ${script} $(id -u) 2> $runs/bpftrace.err &
            bt=$!
            for i in $(seq 120); do grep -q Attaching $runs/bpftrace.txt 2>/dev/null && break; sleep 0.5; done
            status=0
            bash ${./nix/tests/waste-run.sh} $runs || status=$?
            kill -INT $bt; wait $bt || true
            echo "report: $runs/report.json"
            echo "bpftrace: $runs/bpftrace.txt"
            exit $status
          '');
        };
      };

      # `nix develop` gives every component's build dependencies for meson/ninja work.
      devShells.${system}.default = pkgs.mkShell {
        inputsFrom = lib.attrValues (lib.getAttrs packageNames nitronic);
      };

      checks.${system} = {
        headless-boot = nitronic.callPackage ./nix/tests/headless-boot.nix { };

        # The shell's automation test modules, each in its own headless shell with fake
        # NetworkManager and UPower, failing on criticals, warnings and crashes through
        # shutdown (nix/tests/automation.nix). Out of CI for the same reason as
        # conventions; run it before pushing shell changes.
        automation = nitronic.callPackage ./nix/tests/automation.nix { };

        # Counts of what the shell does at idle, from start to leisure and on each daily
        # path, held against shell/tests/waste-baseline.json: fails when one rose
        # (nix/tests/waste.nix, the performance skill). Out of CI like automation; run it
        # before pushing shell changes. `.report` is the measurement alone.
        waste = nitronic.callPackage ./nix/tests/waste.nix { };

        # The shell's conventions check (.claude/rules/shell.md) over the source alone, no
        # build. Kept out of CI and the package build so a style slip never mails the owner
        # or breaks their update; run it before pushing shell changes.
        conventions = pkgs.runCommand "nitronic-shell-conventions"
          { nativeBuildInputs = [ pkgs.python3 ]; } ''
            python3 ${./shell/tests/conventions.py} --self-test \
              --potfiles ${./shell/po/POTFILES.in} ${./shell/src}
            touch $out
          '';

        # The shell built with tests on, running its unit suite (shell/tests/unit-c). Out of
        # CI and the package build for the same reason as conventions; run it before
        # pushing shell changes.
        unit-tests = nitronic.nitronic-shell.overrideAttrs (old: {
          pname = "nitronic-shell-unit-tests";
          mesonFlags = lib.remove "-Dtests=false" old.mesonFlags ++ [ "-Dtests=true" ];
          doCheck = true;
          mesonCheckFlags = [ "--suite" "unit" ];
          # the autorun sniffer's test guesses content types from shared-mime-info
          preCheck = (old.preCheck or "") + ''
            export XDG_DATA_DIRS=${pkgs.shared-mime-info}/share''${XDG_DATA_DIRS:+:$XDG_DATA_DIRS}
          '';
        });
      };

      nixosModules.default = import ./nix/nixos { overlay = self.overlays.default; };
    };
}
