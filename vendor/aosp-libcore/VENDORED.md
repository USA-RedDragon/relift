# AOSP libcore: Java class library sources

The Java sources of Android's core library at tag `android-5.1.1_r38` of
[platform/libcore](https://android.googlesource.com/platform/libcore/+/refs/tags/android-5.1.1_r38)
(tag object `ae4cf5cb2799a33e95369ef03f1afade9770e8ad`, commit
`efd369d996fd38c50a50ea0de8f20507253cb6de`). It is the last tag whose
`java.lang.String` keeps `char[] value` with `offset`, `count` and `hashCode`
fields, the layout relift's shared Java object model (`runtime/cpus/jobj`)
uses. The Android guest and the Java ME guest both build their class
libraries from this one copy; Java ME takes the CLDC subset.

Fetched with:

```sh
git init up && cd up
git fetch --depth 1 https://android.googlesource.com/platform/libcore \
  refs/tags/android-5.1.1_r38:refs/tags/android-5.1.1_r38
git checkout android-5.1.1_r38
```

## What is here

Every `.java` file under `luni`, `libart`, `dalvik`, `xml` and `json`
`src/main/java`, plus the two resource files
`luni/src/main/java/java/security/security.properties` and
`luni/src/main/java/java/util/logging/logging.properties`: 1456 files, byte for
byte as upstream, at their upstream paths. There are no local changes; relift's
lifter and runtime adapt to them instead.

Also from upstream, unchanged: `NOTICE` (the libcore notice file, with the
Apache Harmony, ICU, kXML and W3C notices) and the `MODULE_LICENSE_*` markers
of `luni`, `dalvik` and `json`.

Added by relift:

- `LICENSES.tsv`: the license of every vendored file, from that file's own
  leading comment block.
- `LICENSE-APACHE-2.0`: the Apache License 2.0 from
  <https://www.apache.org/licenses/LICENSE-2.0.txt>, SHA-256
  `cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30`.
- `LICENSE-W3C-2002`: the W3C Software Notice and License (2002-12-31) as text,
  from <https://www.w3.org/Consortium/Legal/2002/copyright-software-20021231>
  (page SHA-256 `b297963744c1fd2561233e56cddafaf1c4f6584a3ce59558b0221c2951b8f244`).
- `xml/src/main/java/org/xmlpull/v1/LICENSE.txt`: the XmlPull API license the
  `org.xmlpull.v1` headers refer to ("see accompanying LICENSE.txt"), which the
  libcore tree does not carry. From
  <http://www.xmlpull.org/v1/download/unpacked/LICENSE.txt>, SHA-256
  `4eeafa29d1d9a0cdbdad0f5178cd553527329b57b5808ffe912cb9c698343612`; the same
  bytes are in the upstream repository
  [xmlpull-xpp3](https://github.com/xmlpull-xpp3/xmlpull-xpp3/blob/085676375026139e2f6defc63f212177c0e2281b/xmlpull/LICENSE.txt)
  at commit `085676375026139e2f6defc63f212177c0e2281b`. `XmlPullParserException.java`
  there matches libcore's byte for byte (after line endings); Android edited the
  other API files, and its edits come with libcore's Apache-2.0 notice.

Not here: native code (`luni/src/main/native`, `dalvik/src/main/native`; the
relift runtime implements the natives), tests and benchmarks, `luni/src/main/files`
(certificates and test data), and the `package.html` and `README.txt` documentation
files.

## Licenses

From `LICENSES.tsv`:

| Files | License |
|---|---|
| 1280 | Apache-2.0 (Apache Harmony and the Android Open Source Project; one, `java/util/prefs/NodeSet.java`, has no header and falls under `luni`'s Apache-2.0 marker and `NOTICE`; one also holds public-domain code) |
| 106 | public domain (JSR-166 `java.util.concurrent` and the queue and deque classes, SAX 2) |
| 15 | public domain (SAX classes marked "No warranty; no copyright -- use this as you will") |
| 5 | public domain (XmlPull API v1, `org.xmlpull.v1`, by its `LICENSE.txt`) |
| 39 | W3C Software Notice and License 2002 (`org.w3c.dom`, `org.w3c.dom.ls`, `org.w3c.dom.traversal`) |
| 9 | ICU License (`libcore.icu` collation and converters, `java.nio.charset.Charset*ICU`, `java.util.Grego`) |
| 2 | MIT (kXML 2: `org.kxml2.io.KXmlParser`, `KXmlSerializer`) |

None is under the GPL or LGPL; OpenJDK's GPL class library (`ojluni`, in later
Android versions) is not used. The W3C and ICU licenses are permissive and need
their notices shipped: `relift/licenses/runtime-notices.json` lists `NOTICE`,
`LICENSE-APACHE-2.0`, `LICENSE-W3C-2002` and the XmlPull `LICENSE.txt`, so they are
in every game's runtime notices.

## Updating

Fetch the new tag as above, copy the same file set, regenerate `LICENSES.tsv`
from each file's leading comment block, review any file whose license changed,
and update this file and the notice manifest. A newer tag changes `String`'s
layout (Android 6 moved to inline characters), so moving past 5.1.1 is a
`jobj` design change, not an update.

## Full license texts

### W3C Software Notice and License (2002-12-31)

```text
W3C SOFTWARE NOTICE AND LICENSE (2002-12-31)
Source: https://www.w3.org/Consortium/Legal/2002/copyright-software-20021231

This work (and included software, documentation such as READMEs, or other
related items) is being provided by the copyright holders under the following
license.

License

By obtaining, using and/or copying this work, you (the licensee) agree that
you have read, understood, and will comply with the following terms and
conditions.

Permission to copy, modify, and distribute this software and its
documentation, with or without modification, for any purpose and without fee
or royalty is hereby granted, provided that you include the following on ALL
copies of the software and documentation or portions thereof, including
modifications:

- The full text of this NOTICE in a location viewable to users of the
    redistributed or derivative work.

- Any pre-existing intellectual property disclaimers, notices, or terms and
    conditions. If none exist, the W3C Software Short Notice should be
    included (hypertext is preferred, text is permitted) within the body of
    any redistributed or derivative code.

- Notice of any changes or modifications to the files, including the date
    changes were made. (We recommend you provide URIs to the location from
    which the code is derived.)

Disclaimers

THIS SOFTWARE AND DOCUMENTATION IS PROVIDED "AS IS," AND COPYRIGHT HOLDERS
MAKE NO REPRESENTATIONS OR WARRANTIES, EXPRESS OR IMPLIED, INCLUDING BUT NOT
LIMITED TO, WARRANTIES OF MERCHANTABILITY OR FITNESS FOR ANY PARTICULAR
PURPOSE OR THAT THE USE OF THE SOFTWARE OR DOCUMENTATION WILL NOT INFRINGE ANY
THIRD PARTY PATENTS, COPYRIGHTS, TRADEMARKS OR OTHER RIGHTS.

COPYRIGHT HOLDERS WILL NOT BE LIABLE FOR ANY DIRECT, INDIRECT, SPECIAL OR
CONSEQUENTIAL DAMAGES ARISING OUT OF ANY USE OF THE SOFTWARE OR DOCUMENTATION.

The name and trademarks of copyright holders may NOT be used in advertising or
publicity pertaining to the software without specific, written prior
permission. Title to copyright in this software and any associated
documentation will at all times remain with copyright holders.
```

### ICU License

As carried in the upstream `NOTICE`:

```text

Copyright (c) 1995-2014 International Business Machines Corporation and others

All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, and/or sell copies of the Software, and to permit persons
to whom the Software is furnished to do so, provided that the above
copyright notice(s) and this permission notice appear in all copies of
the Software and that both the above copyright notice(s) and this
permission notice appear in supporting documentation.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT
OF THIRD PARTY RIGHTS. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR
HOLDERS INCLUDED IN THIS NOTICE BE LIABLE FOR ANY CLAIM, OR ANY
SPECIAL INDIRECT OR CONSEQUENTIAL DAMAGES, OR ANY DAMAGES WHATSOEVER
RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF
CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

Except as contained in this notice, the name of a copyright holder
shall not be used in advertising or otherwise to promote the sale, use
or other dealings in this Software without prior written authorization
of the copyright holder.

All trademarks and registered trademarks mentioned herein are the
property of their respective owners.
```

### XmlPull API

```text
XMLPULL API IS FREE
-------------------

All of the XMLPULL API source code, compiled code, and documentation 
contained in this distribution *except* for tests (see separate LICENSE_TESTS.txt)
are in the Public Domain.

XMLPULL API comes with NO WARRANTY or guarantee of fitness for any purpose.

Initial authors:

  Stefan Haustein
  Aleksander Slominski

2001-12-12

```
