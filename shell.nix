{ pkgs ? import <nixpkgs> {} }:

pkgs.mkShell {
  packages = with pkgs; [
    gcc
    pkg-config
    sqlite
		gtk4
		glib
		gobject-introspection
  ];
}
