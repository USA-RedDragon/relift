# Tooling and checks

This page lists how to check a change before it lands, and how the docs are built and checked.

## Before you contribute

Read [Architecture](../concepts/architecture.md): section 0 lists the hard rules. Turn on the hooks of `.pre-commit-config.yaml`:

```sh
pre-commit install --hook-type pre-commit --hook-type pre-push
```

`scripts/ci/all.sh` runs every CI job that this computer can run, in parallel, with the scripts that the workflows call. Stopping it (Ctrl-C, or TERM or HUP) stops every job it started, on the Mac too.

## The docs

The pages are Markdown, the README and the `docs` folder and the `README.md` of each folder that [the site outline](../nav.md) lists. [docgen](https://docgen.mcswain.dev/) fills the generated facts: a marker holds a fact that comes from the repository, such as an excerpt of a file, a constant, the usage of a binary or the settings table, and its body is never edited by hand.

<!-- docgen:text text="go run github.com/USA-RedDragon/docgen@{docgen} update" code=sh -->
```sh
go run github.com/USA-RedDragon/docgen@v0.2.9 update
```
<!-- /docgen:text -->

```sh
scripts/docs/check.sh
```

This runs the pinned `docgen check -diff` across the repository. It reports stale markers, unused regions and broken links. The check skips three upstream pages whose links refer to their original repositories: the h263-rs-yuv and Ruffle licenses and the Ruffle AVM2 optimizer README. It uses a temporary Git index so the files stay in place and your staging area stays unchanged.

`docs/site/build.sh` builds the pages into a static site with pandoc and Graphviz (`dot`); `scripts/ci/docs.sh` runs docgen, installs the pinned pandoc and builds. The build fails on a page that is in the outline and not written, a Markdown page under `docs` that is not in the outline, and any link, image or heading anchor of a built page that does not resolve.

Keep flowcharts in `mermaid` fences for GitHub. The site renders them to inline SVG at build time. Use one `-->` or `-.->` edge per line, alphanumeric node IDs and double-quoted labels as in [Architecture](../concepts/architecture.md). The filter rejects other Mermaid syntax rather than publishing it as code.
