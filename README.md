# Package Manager

Native braille package browser for Bread devices: Braille Reader 2.6 and NLS eReader 3.0.1/3.1.0. It installs, upgrades and removes Entware packages from the Openbread feeds.

`source/` builds against the Bread app runtime (`app.h` from [bread-sdk](https://github.com/LibreBraille/bread-sdk)). [Cellshock](https://github.com/LibreBraille/cellshock) compiles it and runs `package_app.py --binary package-manager --output package-manager.ipk` to write the package. `package_app.py --print-version` prints the package version.
