
name: SVG converter

on:
  workflow_dispatch:
    inputs:
      svg_version:
        description: SVG version
        required: true
        type: choice
        options:
          - SVG 1.0
          - SVG 1.1
          - SVG 1.1 second edition
          - SVG tiny 1.1
          - SVG basic 1.1
          - SVG tiny 1.2
          - SVG 2
        default: SVG 1.1

      convert_to:
        description: Convert to
        required: true
        type: choice
        options:
          - .jpg
          - .png
          - .gif
          - XML android vector drawable
        default: .png

      vector_api:
        description: Your Android Vector Drawable version
        required: true
        type: choice
        options:
          - VectorDrawable 1.0 API 21
          - VectorDrawable API 22
          - VectorDrawable API 23
          - VectorDrawable API 24
          - VectorDrawable API 26
          - VectorDrawable API 28
          - VectorDrawable API 29
          - VectorDrawable API 30
          - VectorDrawable API 31
          - VectorDrawable API 32
          - VectorDrawable API 33
          - VectorDrawable API 34
          - VectorDrawable API 35
          - VectorDrawable API 36
          - I didn't choose this
        default: I didn't choose this

jobs:
  convert:
    runs-on: ubuntu-latest

    steps:
      - name: Checkout repository
        uses: actions/checkout@v4

      - name: Setup Python
        uses: actions/setup-python@v5
        with:
          python-version: '3.12'

      - name: Install libraries and text renderer
        run: |
          sudo apt-get update
          sudo apt-get install -y inkscape fonts-noto-core fonts-noto-extra fonts-noto-cjk
          python -m pip install pillow fonttools

      - name: Install SVG text processing dependencies
        run: |
          python -m pip install arabic-reshaper python-bidi

      - name: Download XLink resources and convert
        env:
          SVG_VERSION: ${{ inputs.svg_version }}
          OUTPUT_FORMAT: ${{ inputs.convert_to }}
          VECTOR_API: ${{ inputs.vector_api }}
        run: |
          set -euo pipefail
          mkdir -p output

          cat > converter.py <<'PY'
          import os
          import ssl
          import base64
          import socket
          import ipaddress
          import mimetypes
          import urllib.request
          import urllib.error
          import subprocess
          import copy
          import re
          import xml.etree.ElementTree as ET

          from pathlib import Path
          from urllib.parse import urlsplit, urlunsplit, unquote, urljoin
          from PIL import Image

          import arabic_reshaper
          from bidi.algorithm import get_display

          SOURCE = Path("SVG/input.svg").resolve()
          OUTPUT = Path("output").resolve()

          MAX_SIZE = 20 * 1024 * 1024
          TIMEOUT = 15
          MAX_REDIRECTS = 5

          SVG_NS = "http://www.w3.org/2000/svg"
          XLINK_NS = "http://www.w3.org/1999/xlink"

          ET.register_namespace("", SVG_NS)
          ET.register_namespace("xlink", XLINK_NS)

          if not SOURCE.is_file():
              raise FileNotFoundError("SVG/input.svg not found")

          def check_public_host(host):
              if not host:
                  raise ValueError("Missing hostname")

              addresses = socket.getaddrinfo(
                  host, None, type=socket.SOCK_STREAM
              )

              for item in addresses:
                  ip = ipaddress.ip_address(
                      item[4][0].split("%")[0]
                  )

                  if not ip.is_global:
                      raise ValueError(
                          "Non-public IP rejected: " + str(ip)
                      )

          class NoRedirect(urllib.request.HTTPRedirectHandler):
              def redirect_request(
                  self, req, fp, code, msg, headers, newurl
              ):
                  return None

          opener = urllib.request.build_opener(
              NoRedirect,
              urllib.request.HTTPSHandler(
                  context=ssl.create_default_context()
              )
          )

          def download_resource(url):
              current = url

              for attempt in range(MAX_REDIRECTS + 1):
                  parts = urlsplit(current)

                  if parts.scheme not in ("http", "https"):
                      raise ValueError("Only HTTP/HTTPS allowed")

                  if parts.username or parts.password:
                      raise ValueError("URL credentials rejected")

                  check_public_host(parts.hostname)

                  request = urllib.request.Request(
                      current,
                      headers={
                          "User-Agent": "SVG-Converter/2.0",
                          "Accept": "image/*, application/xml, text/xml"
                      }
                  )

                  try:
                      response = opener.open(
                          request, timeout=TIMEOUT
                      )

                  except urllib.error.HTTPError as error:
                      if error.code not in (301, 302, 303, 307, 308):
                          raise

                      location = error.headers.get("Location")

                      if not location:
                          raise ValueError("Redirect without Location")

                      current = urljoin(current, location)
                      continue

                  with response:
                      final_url = response.geturl()
                      final_parts = urlsplit(final_url)

                      check_public_host(final_parts.hostname)

                      if final_parts.scheme not in ("http", "https"):
                          raise ValueError("Invalid redirect scheme")

                      length = response.headers.get("Content-Length")

                      if length and int(length) > MAX_SIZE:
                          raise ValueError("Resource exceeds 20 MB")

                      content = response.read(MAX_SIZE + 1)

                      if len(content) > MAX_SIZE:
                          raise ValueError("Resource exceeds 20 MB")

                      mime = response.headers.get(
                          "Content-Type", ""
                      ).split(";")[0].strip()

                      if not mime:
                          mime = mimetypes.guess_type(
                              final_parts.path
                          )[0] or "application/octet-stream"

                      return content, mime

              raise ValueError("Too many redirects")

          def embed_resource(ref):
              ref = ref.strip()

              if ref.startswith("#") or ref.startswith("data:"):
                  return ref

              parts = urlsplit(ref)
              fragment = parts.fragment

              if parts.scheme in ("http", "https"):
                  url = urlunsplit((
                      parts.scheme,
                      parts.netloc,
                      parts.path,
                      parts.query,
                      ""
                  ))

                  content, mime = download_resource(url)

              elif parts.scheme:
                  raise ValueError(
                      "Unsupported resource scheme: " + parts.scheme
                  )

              else:
                  if parts.netloc:
                      raise ValueError("Protocol-relative URL rejected")

                  local_path = (
                      SOURCE.parent / unquote(parts.path)
                  ).resolve()

                  try:
                      local_path.relative_to(Path.cwd().resolve())
                  except ValueError:
                      raise ValueError(
                          "Local path outside repository rejected"
                      )

                  if not local_path.is_file():
                      raise FileNotFoundError(
                          "Referenced local resource not found: " + ref
                      )

                  if local_path.stat().st_size > MAX_SIZE:
                      raise ValueError("Local resource exceeds 20 MB")

                  content = local_path.read_bytes()

                  mime = mimetypes.guess_type(
                      str(local_path)
                  )[0] or "application/octet-stream"

              encoded = base64.b64encode(content).decode("ascii")
              result = f"data:{mime};base64,{encoded}"

              if fragment:
                  result += "#" + fragment

              return result

          tree = ET.parse(SOURCE)
          original_root = tree.getroot()

          downloaded = 0

          for element in original_root.iter():
              href = (
                  element.get(f"{{{XLINK_NS}}}href")
                  or element.get("href")
              )

              if not href:
                  continue

              if href.startswith("#") or href.startswith("data:"):
                  continue

              embedded = embed_resource(href)

              if element.get(f"{{{XLINK_NS}}}href") is not None:
                  element.set(f"{{{XLINK_NS}}}href", embedded)
              else:
                  element.set("href", embedded)

              downloaded += 1

          # Detect Persian and Arabic characters.

          RTL_PATTERN = re.compile(
              r"[\u0600-\u06FF\u0750-\u077F"
              r"\u08A0-\u08FF\uFB50-\uFDFF\uFE70-\uFEFF]"
          )

          def contains_rtl(text):
              return bool(text and RTL_PATTERN.search(text))

          def contains_ltr(text):
              return bool(
                  text and re.search(r"[A-Za-z0-9]", text)
              )

          def get_text_content(element):
              parts = []

              if element.text:
                  parts.append(element.text)

              for child in element:
                  parts.extend(get_text_content(child))

                  if child.tail:
                      parts.append(child.tail)

              return parts

          def create_direction_svg(direction):
              root = copy.deepcopy(original_root)

              if direction == "rtl":
                  root.set("direction", "rtl")
              else:
                  root.set("direction", "ltr")

              for element in root.iter():
                  tag = element.tag.split("}")[-1]

                  if tag not in ("text", "tspan", "textPath"):
                      continue

                  content = "".join(get_text_content(element))

                  if direction == "rtl":
                      if contains_rtl(content):
                          element.set("direction", "rtl")
                          element.set("unicode-bidi", "plaintext")

                          if element.get("text-anchor") is None:
                              element.set("text-anchor", "end")

                      elif contains_ltr(content):
                          element.set("direction", "ltr")
                          element.set("unicode-bidi", "plaintext")

                  else:
                      element.set("direction", "ltr")

              data = ET.tostring(
                  root,
                  encoding="utf-8",
                  xml_declaration=True
              )

              path = OUTPUT / f"converted-{direction}.svg"
              path.write_bytes(data)

              return path, data

          rtl_svg, rtl_data = create_direction_svg("rtl")
          ltr_svg, ltr_data = create_direction_svg("ltr")

          print("RTL and LTR SVG files created")
          print("Embedded resources:", downloaded)

          version = os.environ["SVG_VERSION"]
          output_format = os.environ["OUTPUT_FORMAT"]
          api = os.environ["VECTOR_API"]

          (OUTPUT / "metadata.txt").write_text(
              f"SVG version: {version}\n"
              f"Output: {output_format}\n"
              f"Vector API: {api}\n"
              f"Embedded resources: {downloaded}\n",
              encoding="utf-8"
          )

          def render_raster(svg_path, direction):
              png_path = OUTPUT / f"temp-{direction}.png"

              subprocess.run(
                  [
                      "inkscape",
                      str(svg_path),
                      "--export-filename",
                      str(png_path)
                  ],
                  check=True
              )

              with Image.open(png_path) as source:
                  image = source.copy()

              if output_format == ".png":
                  destination = OUTPUT / f"converted-{direction}.png"
                  image.save(destination, format="PNG")

              elif output_format == ".jpg":
                  destination = OUTPUT / f"converted-{direction}.jpg"
                  image.convert("RGB").save(
                      destination, format="JPEG", quality=95
                  )

              elif output_format == ".gif":
                  destination = OUTPUT / f"converted-{direction}.gif"
                  image.convert("RGBA").save(
                      destination, format="GIF"
                  )

              png_path.unlink(missing_ok=True)

          if output_format in (".png", ".jpg", ".gif"):
              render_raster(rtl_svg, "rtl")
              render_raster(ltr_svg, "ltr")

          elif output_format == "XML android vector drawable":

              for element in original_root.iter():
                  if element.tag.split("}")[-1] == "image":
                      raise ValueError(
                          "Android VectorDrawable does not support "
                          "raster images."
                      )

              tool_dir = Path("/tmp/svg2vd")

              subprocess.run(
                  [
                      "git", "clone", "--depth", "1",
                      "https://github.com/jaredh/svg2vd.git",
                      str(tool_dir)
                  ],
                  check=True
              )

              subprocess.run(
                  ["chmod", "+x", "gradlew"],
                  cwd=tool_dir,
                  check=True
              )

              subprocess.run(
                  ["./gradlew", "build"],
                  cwd=tool_dir,
                  check=True
              )

              jars = list(
                  (tool_dir / "build" / "libs").glob("*.jar")
              )

              jars = [
                  jar for jar in jars
                  if not jar.name.endswith("-plain.jar")
              ]

              if not jars:
                  raise FileNotFoundError(
                      "svg2vd executable JAR not found"
                  )

              converter_jar = jars[0]

              def make_text_paths(source, destination):
                  subprocess.run(
                      [
                          "inkscape",
                          str(source),
                          "--actions="
                          "select-by-element:text;"
                          "object-to-path;"
                          f"export-filename:{destination};"
                          "export-do"
                      ],
                      check=True
                  )

                  if not destination.is_file():
                      raise RuntimeError(
                          "Could not convert SVG text to paths"
                      )

              for direction, source in (
                  ("rtl", rtl_svg),
                  ("ltr", ltr_svg)
              ):
                  path_svg = OUTPUT / f"paths-{direction}.svg"
                  destination_dir = OUTPUT / f"vector-{direction}"
                  destination_dir.mkdir(exist_ok=True)

                  make_text_paths(source, path_svg)

                  subprocess.run(
                      [
                          "java", "-jar", str(converter_jar),
                          "-f", str(path_svg),
                          str(destination_dir)
                      ],
                      check=True
                  )

                  xml_files = list(destination_dir.glob("*.xml"))

                  if not xml_files:
                      raise RuntimeError(
                          "VectorDrawable XML was not generated"
                      )

                  final_xml = OUTPUT / f"converted-{direction}.xml"
                  xml_files[0].replace(final_xml)

                  path_svg.unlink(missing_ok=True)

              print("Android VectorDrawable files created")

          else:
              raise ValueError(
                  "Unsupported output format: " + output_format
              )

          print("Conversion completed successfully")

          PY

          python converter.py

      - name: Upload output
        uses: actions/upload-artifact@v4
        with:
          name: SVG-converter-output
          path: output/
          if-no-files-found: error
          retention-days: 30
          
