# apt-downgrade

<small>por [alanjmrt94](https://github.com/alanjmrt94) · Launchpad: [~alanjmrt94](https://launchpad.net/~alanjmrt94) · PPA: [ubuntu-tools](https://launchpad.net/~alanjmrt94/+archive/ubuntu/ubuntu-tools) · paraguas: [ubuntu-tools](https://github.com/alanjmrt94/ubuntu-tools) · <a href="README.md">Read in English</a></small>

[![CI](https://github.com/alanjmrt94/apt-downgrade/actions/workflows/ci.yml/badge.svg)](https://github.com/alanjmrt94/apt-downgrade/actions/workflows/ci.yml)

Herramienta de línea de comandos para hacer downgrade de paquetes en Ubuntu/Debian.

- **package** (por defecto): `--current` → `--downgrade` (soporta `--map` / varios pares).
- **phasing**: revertir paquetes en actualización *phased*.
- **release** (experimental): plan hacia una release Ubuntu anterior.
- **proposed**: revertir paquetes instalados desde `*-proposed` o pockets nightly.

**Versión:** 1.5.5-beta — phasing, rollback proposed/nightly, release experimental, stonking, completions, CI sanitización. Es una beta: conviene probar apply en un sistema descartable.

## Uso

```bash
# Ayuda
apt-downgrade --help

# Modo package — simular (sin sudo)
apt-downgrade --current <version_actual> --downgrade <version_objetivo> --dry-run

# Varios pares en una sola corrida
apt-downgrade --map 1.2.3-1=1.0.0-1 --map 9.0=8.0 --dry-run

# Plan JSON (implica dry-run; incluye schema_version)
apt-downgrade --current <version_actual> --downgrade <version_objetivo> --json

# Phasing — paquetes en (phased N%)
apt-downgrade phasing --dry-run
apt-downgrade phasing --show-pending --dry-run
apt-downgrade phasing --include 'nvidia-*' --dry-run

# Release — EXPERIMENTAL; por defecto dry-run
apt-downgrade release --list-targets
apt-downgrade release --to noble --dry-run --write-plan /tmp/plan.sh

# Proposed / nightly — volver a la versión estable de la serie
apt-downgrade proposed --dry-run
apt-downgrade proposed --json

# Aplicar downgrade de paquetes
sudo apt-downgrade --current <version_actual> --downgrade <version_objetivo> --yes
```

Man en español: `man -L es 1 apt-downgrade`.

### Flujo (modo package)

1. Lista paquetes con `apt list --installed` (no requiere root).
2. Filtra coincidencias exactas de `--current` (o cada `--map`).
3. Muestra resumen y el comando `apt install --allow-downgrades ...`.
4. Con `--dry-run` / `--json` termina sin cambios.
5. La instalación exige root; si faltan privilegios, falla antes de preguntar.
6. Si no, pide confirmación salvo `--yes`. `--yes` también pasa `-y` a apt.

Package, **phasing** y **proposed** aplican después de confirmar. **release**
queda en dry-run salvo `--apply`. Si están `--apply` y `--dry-run` juntos, gana
dry-run.

### Advertencias de release

`release` puede romper Ubuntu. Queda en dry-run salvo `--apply` **y**
`--i-understand-this-can-break-ubuntu` (más root). Los essential no se
eliminan solos salvo `--allow-essential-changes`.
El planner consulta paquetes con lists apt aisladas de la serie **destino**,
no de la serie actual. El apply aborta si ese probe no encuentra paquetes.
Si el apply falla, no reescribe la identidad. `--restore-sources` conserva el
symlink de `/etc/os-release` y restaura el contenido del archivo destino. Restore
también exige `--yes` y `--i-understand-this-can-break-ubuntu`. El probe aislado
usa HTTPS contra el host de archivo Ubuntu que corresponda (`archive` o `ports`).

## Desarrollo local

### Requisitos

```bash
sudo apt update
sudo apt install build-essential debhelper curl
# Para firmar y subir al PPA:
sudo apt install devscripts dput
```

### Compilar, testear e instalar

```bash
make build          # binario en build/apt-downgrade
make test           # tests con fixtures (sin tocar el sistema)
./scripts/ci-check-metadata.sh
./scripts/ci-check-sanitized-docs.sh
make install        # instala en /usr/bin (usar DESTDIR=... para staging)
make uninstall
make package        # genera dist/apt-downgrade_1.5.5-2~beta1_<arch>.deb
make deb            # paquete binario con debhelper → dist/
make deb-src        # paquete fuente → dist/
make sign           # firma el .changes en dist/

```

Los artefactos (`.deb`, `.changes`, `.buildinfo`, `.dsc`, …) quedan en `dist/` (gitignore).

Helpers solo locales (gitignore; no se pushean): `scripts/build-deb.sh`,
`scripts/ppa-release-series.sh`, `tests/test-language.sh`,
`tests/run-phasing-test.sh`, `fix-downgrades.sh`, `tests/vm/` y
`tests/docker/`. El CI usa `make test`, `scripts/ci-check-metadata.sh` y
`scripts/ci-check-sanitized-docs.sh`.

### CI (GitHub Actions)

En pushes/PRs a `main` que tocan código, packaging, tests o CI.
Los cambios solo de Markdown (`**.md`) no disparan este workflow.

1. **Lint & metadata** — `shellcheck`, `bash -n`, consistencia VERSION/changelog/LICENSE, docs sanitizadas  
2. **Build/test** — matriz `gcc`/`clang` × Ubuntu 22.04/24.04 con `-Werror`, tests y dry-run real  
3. **Build/test (arm64)** — los mismos tests en `ubuntu-24.04-arm`, más un `.deb` de la arch del runner  
4. **Package & lintian** — `make package`, build con `debhelper`, paquete fuente, artefactos  
5. **Distro matrix** — contenedores `focal`…`stonking`: build, test, `.deb` y source `~serie1`  

No sube al PPA (eso sigue siendo `make ppa-series-upload` en local con tu GPG).

Instalar el `.deb` local (solo si lo querés):

```bash
sudo dpkg -i dist/apt-downgrade_1.5.5-2~beta1_amd64.deb
```

### Idioma

Sigue el locale del sistema (`LANGUAGE` → `LC_ALL` → `LC_MESSAGES` → `LANG`).
Si el idioma no está soportado, usa **inglés**.

Forzar idioma:

```bash
APT_DOWNGRADE_LANG=es apt-downgrade --help
APT_DOWNGRADE_LANG=pt_BR apt-downgrade --help
APT_DOWNGRADE_LANG=zh_TW apt-downgrade --help
```

Idiomas soportados: `en` (default), `es`, `pt`, `pt_BR`, `fr`, `de`, `it`, `ru`,
`zh_CN`, `zh_TW`, `ja`, `ko`, `ar`, `hi`, `nl`, `pl`, `tr`, `gl`, `ca`, `eu`.

### Variables de entorno (tests)

Los overrides de test solo aplican con `APT_DOWNGRADE_ALLOW_HOOKS=1`.
`APT_DOWNGRADE_LIST_CMD` permite reemplazar el comando de listado (por defecto
`apt list --installed`). Los tests usan `cat` sobre un fixture. Los hooks se
parten por espacios y se ejecutan con `execve`; se rechazan metacaracteres de
shell. `APT_DOWNGRADE_OS_RELEASE` y `APT_DOWNGRADE_SOURCES_DIR` usan la misma
puerta. Los comandos de producción (`apt`, `apt-get`, `dpkg`, `curl`) también
corren sin shell. `curl` se recomienda en runtime para el check de espejo de
release.

## Estructura

```
apt-downgrade/
├── src/
│   ├── main.c / apt_util.c / phasing.c / proposed.c / release.c / mode_msgs.c / i18n.*
├── completions/        # bash + zsh
├── tests/
│   ├── fixtures/…                     # CI (list, policy, sources, probes)
│   └── run_tests.sh                   # CI
├── debian/
│   ├── control
│   ├── rules
│   ├── changelog
│   ├── compat          # 12 (Ubuntu 20.04+)
│   ├── copyright
│   └── source/…        # format + options (exclusiones del tarball PPA)
├── man/                # man1 en + localizadas (es, pt, ja, …)
├── scripts/
│   ├── ci-check-metadata.sh           # CI
│   └── ci-check-sanitized-docs.sh     # CI (ppa-release-series.sh solo local)
├── .github/workflows/ci.yml           # GitHub Actions (no va en el tarball PPA)
├── Makefile
├── LICENSE
├── README.md           # English
└── README-es.md        # Español
```

El tarball fuente del PPA excluye `.github/`, `.cursor/`, `dist/`, `build/`,
`scripts/` y `tests/` (ver `debian/source/options`).

## Compatibilidad Ubuntu 20.04–26.x

| Ubuntu | Serie | Upload PPA | Build / CI / `.deb` local |
|--------|--------|------------|---------------------------|
| 20.04 LTS | `focal` | sí | sí |
| 22.04 LTS | `jammy` | sí | sí |
| 24.04 LTS | `noble` | sí | sí |
| 25.04 | `plucky` | **no** (obsolete en Launchpad) | sí |
| 25.10 | `questing` | **no** (obsolete en Launchpad) | sí |
| 26.04 LTS | `resolute` | sí | sí |
| 26.10 | `stonking` | sí | sí |

En 25.04 / 25.10 el PPA **no** tiene serie: usá un `.deb` local/CI o la serie
publicada más cercana (`noble` / `resolute`) si aplica.

- `Build-Depends: debhelper-compat (= 13)` por defecto; el source de Focal usa `debhelper-compat (= 12)`.
- El PPA publica `1.5.5-2~beta1~SERIE1` solo para series uploadables.
- Arquitecturas objetivo del PPA: `amd64` y `arm64`. `make package` nombra el `.deb` según la arch del host.
- Las man del repo llevan `@DISPLAY_VERSION@`; `make package` / `debhelper` estampan `DISPLAY_VERSION` del Makefile.

### Completions

```bash
source completions/apt-downgrade.bash   # bash
source completions/apt-downgrade.zsh    # zsh
```

### Schema JSON

`"schema_version": 1` y `"mode"` (`package` | `phasing` | `proposed` | `release`).
Phasing puede incluir `pending`. Proposed lista paquetes cuya versión instalada
viene de `*-proposed` o nightly. Release: `from`, `to`, `third_party_sources`,
`action` por paquete (`pin` | `remove` | `blocked`).

## PPA: Ubuntu Tools

PPA: **[ppa:alanjmrt94/ubuntu-tools](https://launchpad.net/~alanjmrt94/+archive/ubuntu/ubuntu-tools)**

- Maintainer: `alanjmrt94 <alanjmartinez94@gmail.com>`
- Firma GPG: `5077A813F9AE818752168EA173140C59FF3EBE5D`
- Env opcional: `export SHARED_KEYS=/ruta/a/_shared-keys`  
  (carga `launchpad/ubuntu-tools.env` si existe; sin paths absolutos en el repo)

### Publicar en todas las series (recomendado)

Requiere el helper local `scripts/ppa-release-series.sh` (gitignore).

```bash
sudo apt install devscripts dput
export SHARED_KEYS=/ruta/a/_shared-keys   # opcional

# Generar + firmar para focal jammy noble resolute stonking
make ppa-series

# Firmar y subir todo al PPA
make ppa-series-upload
```

Subconjunto:

```bash
SERIES="jammy noble resolute" make ppa-series-upload
```

### Publicar solo la serie del changelog (ej. resolute)

```bash
make deb-src
make sign
make upload
# o: make ppa-release
```

Seguí los builds en:  
https://launchpad.net/~alanjmrt94/+archive/ubuntu/ubuntu-tools

Instalar:

```bash
sudo add-apt-repository ppa:alanjmrt94/ubuntu-tools
sudo apt update
sudo apt install apt-downgrade
```

### Actualizar

Bump `VERSION` / `DEB_VERSION` en el `Makefile` (y alineá `debian/changelog`
y el test que mira `--help`). Las man toman la versión del Makefile al
compilar. Luego `make ppa-series-upload`. Una beta usa `DEB_VERSION=1~beta1`
para que un `1.5.5-1` posterior quede más nuevo.

## Qué está probado

`make test` y GitHub Actions usan fixtures y dry-run. **Nunca** hacen downgrade
en el host. Una matriz Docker local opcional (contenedores Ubuntu descartables,
fuera del CI) aplicó downgrades reales de package y proposed sobre **1.5.5-beta**
en `focal`…`stonking` (2026-12-30).

| Área | Estado |
| --- | --- |
| Tests unitarios / fixtures (`make test`) | Probado en CI |
| Matriz distro del CI (build, fixtures, `.deb`) | Probado en CI (`focal`…`stonking`) |
| Modo package: dry-run, JSON, `--map`, globs, apply | Probado en la matriz Docker local (paquetes reales del archive) |
| Rollback proposed / nightly con apply | Probado en la matriz Docker local |
| Phasing dry-run / JSON / `--show-pending` / `--hold-phased` | Comandos probados; esas imágenes **no** tenían candidatos `(phased N%)` |
| Release: `--list-targets`, dry-run, JSON, `--write-plan` | Probado en la matriz Docker local |
| Release **apply** (cambio de serie) | **Experimental / riesgoso** — no se corrió en esa matriz; solo en un sistema descartable |
| Completions | Incluidas; no se re-chequearon en la matriz Docker |
| Apply de `phasing --hold-phased` | Solo dry-run en la matriz |
| VM upgrade/downgrade (26.04 ↔ 26.10) | **Sin testear** |
| Conversión total de distro, rollback automático si falla el apply de release, reconstruir PPAs de terceros | Fuera de alcance / sin testear |

## Notas

- Los tests automáticos **nunca** ejecutan un downgrade real.
- No ejecutes `make upload` / `dput` hasta haber firmado el `.changes`.

## Donaciones

Si esta herramienta te sirve, podés apoyar el trabajo acá:

[https://cafecito.app/alanjmrt94](https://cafecito.app/alanjmrt94)
