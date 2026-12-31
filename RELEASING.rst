Releasing a version
===================

Preliminaries
-------------

- Use ``main`` for 3.x releases and ``next`` for 4.0 alphas and betas.
  Stay on the release branch through the post-release commit.  Check
  ``git branch --show-current`` and ``git remote -v`` before pushing.

- Make sure that ``RELEASE_NOTES.md`` and ``ANNOUNCE.md`` are up to
  date.  Link to the release tag in the announcement so that readers
  get the notes for the correct branch.

- Check the version numbers, string and release date in ``include/blosc2.h``.
  Use the full ``BLOSC2_VERSION_STRING`` throughout, e.g. ``4.0.0.alpha1``
  with numeric components ``4``, ``0``, ``0``.

- Check that all public functions are covered in the reference docs::

    $ python3 doc/check_missing_docs.py

  If any are missing, add them to the appropriate ``.rst`` file under
  ``doc/reference/``.  If a function is intentionally left undocumented,
  add it to ``INTENTIONAL_SKIP`` in ``doc/check_missing_docs.py``.

- On the stable line, increase the minor version for new public APIs.
  Bump ``SOVERSION`` in ``blosc/CMakeLists.txt`` for incompatible ABI
  changes, including changes to public structure layouts.  The 4.0
  parameter changes require 11 (3.10.1 uses 10).  Keep it across prereleases
  as long as the ABI stays compatible.  See the
  `SOVERSION guidelines <https://github.com/conda-forge/c-blosc2-feedstock/issues/62#issuecomment-2049675391>`_.

- Commit the changes with::

    $ git commit -a -m "Getting ready for release X.Y.Z"
    $ git push


Testing
-------

From the repository root, use fresh build directories.  For 3.x, run
the default build in ``build-OFF`` without the compute option.  For 4.0,
run both the default build and the MiniExpr compute build::

  (
    set -e
    for compute in OFF ON; do
      cmake -S . -B "build-$compute" -DCMAKE_BUILD_TYPE=Release \
          -DBLOSC2_BUILD_COMPUTE="$compute"
      cmake --build "build-$compute" --config Release
      ctest --test-dir "build-$compute" -C Release --output-on-failure --no-tests=error
    done
  )


Compatibility with the latest 3.x release
------------------------------------------

For 4.0, build the latest stable 3.x tag in a separate source tree.
Use each build's own utilities so that headers and libraries match.
For example, with the 3.x checkout in ``../c-blosc2-3.x``::

  cmake -S ../c-blosc2-3.x -B build-3.x -DCMAKE_BUILD_TYPE=Release
  cmake --build build-3.x --target filegen filegen-vl

Ordinary chunks, VL-block chunks and variable-size chunks must round-trip
in both directions.  Run these checks with a single-configuration CMake
generator, such as Ninja or Unix Makefiles::

  check_blosc_formats() (
    set -e
    writer="$1/compat"
    reader="$2/compat"
    fixtures=$(mktemp -d "$1/fixtures.XXXXXX")
    for codec in blosclz lz4 lz4hc zlib zstd; do
      "$writer/filegen" compress "$codec" "$fixtures/$codec.cdata"
      "$reader/filegen" decompress "$fixtures/$codec.cdata"
    done
    BLOSC_SHUFFLE=NOSHUFFLE BLOSC_SPLITMODE=NEVER \
        "$writer/filegen" compress blizz "$fixtures/blizz.cdata"
    "$reader/filegen" decompress "$fixtures/blizz.cdata"
    "$writer/filegen-vl" compress lz4 "$fixtures/fixed.b2frame"
    "$writer/filegen-vl" compress lz4 "$fixtures/variable.b2frame" --variable-chunks
    "$writer/filegen-vl" compress lz4 "$fixtures/regular.b2frame" --regular
    for frame in "$fixtures"/*.b2frame; do
      "$reader/filegen-vl" decompress "$frame"
    done
  )
  (
    set -e
    for build in build-OFF build-ON; do
      check_blosc_formats "$build" build-3.x
      check_blosc_formats build-3.x "$build"
    done
  )

Check ``test_wrap_roundtrip`` in both 4.0 builds for wrapping and secondary
compression.  Verify separately that a 3.x reader rejects a chunk with
these v7 flags and refuses to open a v4 frame.  Confirm the new features
were actually used, since secondary compression can fall back to an
ordinary chunk.


Forward compatibility testing
-----------------------------

For older readers, generate a legacy fixture with the current build::

  $ BLOSC_BLOSC1_COMPAT=1 BLOSC_SPLITMODE=ALWAYS build-OFF/compat/filegen compress lz4 blosc-lz4-X.Y.Z.cdata

The environment settings above generate the legacy Blosc1 chunk format
with split blocks, as required by the oldest C-Blosc readers.  Without
``BLOSC_BLOSC1_COMPAT``, current releases generate Blosc2 chunks that
C-Blosc 1.x cannot read.  Also generate fixtures without these settings
when checking the current chunk format against older C-Blosc2 releases
that support it.

In order to make sure that we are not breaking forward compatibility,
link and run the `compat/filegen` utility against different versions of
the Blosc library (suggestion: 1.3.0, 1.7.0, 1.11.1, 1.14.1, 2.0.0).

Use the target release's utility to test the file created above::

  $ /path/to/older/filegen decompress blosc-lz4-X.Y.Z.cdata

Repeat this for every codec shipped with Blosc (blosclz, lz4, lz4hc, zlib and
zstd), skipping codecs not supported by the target release (for example,
Zstd in C-Blosc 1.3.0 and 1.7.0).

For shuffle-only fixtures, use the matching inverse operation instead of
``decompress``::

  $ build-OFF/compat/filegen unshuffle compat/shuffle-2.20.0.cdata
  $ build-OFF/compat/filegen bitunshuffle compat/bitshuffle-2.20.0.cdata

Readers predating VL-block support should reject the VL-block fixtures
above.  The ``--regular`` fixture uses regular chunks of varying sizes in
the same cframe (frame v3 ``FRAME_VARIABLE_CHUNKS`` flag).

Tagging
-------

- For 4.0 alphas, tag only ``c-blosc2``.  Its GitHub tag runs CMake and
  fuzz tests.  Keep ``python-blosc2`` untagged for this release.  Tags
  in that repository trigger its
  `wheel build and PyPI upload <https://github.com/Blosc/python-blosc2/blob/main/.github/workflows/cibuildwheels.yml>`_.

- Verify the tested commit on the release branch.  Create an annotated
  tag for that commit and push only that tag to each release remote.
  For example, on ``next`` with Codeberg as ``origin`` and GitHub as ``github``::

    $ version=4.0.0.alpha1
    $ git tag -a "v$version" -m "Tagging version $version" HEAD
    $ git push origin "refs/tags/v$version"
    $ git push github "refs/tags/v$version"

- At https://github.com/Blosc/c-blosc2/releases/new select the existing
  tag and copy the corresponding section of ``RELEASE_NOTES.md``.  Mark
  4.0 alphas and betas as pre-releases.  Leave the latest stable release
  on the 3.x line.


Check documentation
-------------------

Skip blogsite publication for 4.0 alphas.  Keep the public documentation
on 3.x and revisit publication when the first 4.0 beta is planned.
Until then, the following steps apply only to 3.x releases.

Go to `blogsite actions <https://github.com/Blosc/blogsite/actions>`_ and trigger a build
by going to the last run and clicking on "Re-run all jobs".

Wait up to 10 min and go to the `blosc2 docs <https://www.blosc.org/c-blosc2/c-blosc2.html>`_
and check that it contains the updated docs.


Announcing
----------

- Send an announcement to the blosc and comp.compression mailing lists.
  Use the ``ANNOUNCE.md`` file as skeleton (likely as the definitive version).

- Toot about it from the @Blosc2 account in https://fosstodon.org.


Post-release actions
--------------------

- On ``main``, advance the 3.x patch version in ``include/blosc2.h``
  (e.g. ``3.10.1`` to ``3.10.2.dev``).  On ``next``, advance the prerelease
  string (e.g. ``4.0.0.alpha1`` to ``4.0.0.alpha2.dev``) and keep the
  numeric components at ``4.0.0``.

- Create new headers for adding new features in ``RELEASE_NOTES.md``
  and add this place-holder instead:

  #XXX version-specific blurb XXX#

- Commit the changes::

  $ git commit -a -m"Post X.Y.Z release actions done"
  $ git push

That's all folks!


.. Local Variables:
.. mode: rst
.. coding: utf-8
.. fill-column: 70
.. End:
