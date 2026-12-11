set -euo pipefail

sudo apt-get -o Acquire::Retries=3 update
if apt-cache policy | grep -E 'release .*o=Ubuntu,a=resolute,' >/dev/null; then
  exit 0
fi

grep -Fxq 'ID=ubuntu' /etc/os-release
grep -Fxq 'VERSION_CODENAME=resolute' /etc/os-release
case "$(dpkg --print-architecture)" in
  amd64)
    archive=https://archive.ubuntu.com/ubuntu
    security=https://security.ubuntu.com/ubuntu
    ;;
  arm64)
    archive=https://ports.ubuntu.com/ubuntu-ports
    security="$archive"
    ;;
  *)
    exit 1
    ;;
esac

keyring=/usr/share/keyrings/ubuntu-archive-keyring.gpg
test -r "$keyring"
sudo tee /etc/apt/sources.list.d/lux-ubuntu-fallback.sources >/dev/null <<APT
Types: deb
URIs: $archive
Suites: resolute resolute-updates
Components: main restricted universe multiverse
Signed-By: $keyring

Types: deb
URIs: $security
Suites: resolute-security
Components: main restricted universe multiverse
Signed-By: $keyring
APT
sudo apt-get -o Acquire::Retries=3 -o APT::Update::Error-Mode=any update
