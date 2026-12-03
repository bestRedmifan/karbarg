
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
import unicodedata
import xml.etree.ElementTree as ET

from pathlib import Path
from urllib.parse import (
    urlsplit, urlunsplit, unquote, urljoin
)
from PIL import Image

SOURCE = Path("SVG/input.svg").resolve()
OUTPUT = Path("output").resolve()

MAX_SIZE = 20 * 1024 * 1024
TIMEOUT = 15
MAX_REDIRECTS = 5

SVG_NS = "http://www.w3.org/2000/svg"
XLINK_NS = "http://www.w3.org/1999/xlink"

ET.register_namespace("", SVG_NS)
ET.register_namespace("xlink", XLINK_NS)

OUTPUT.mkdir(parents=True, exist_ok=True)

if not SOURCE.is_file():
    raise FileNotFoundError("SVG/input.svg not found")


def check_public_host(host):
    if not host:
        raise ValueError("Missing hostname")

    addresses = socket.getaddrinfo(
        host, None, type=socket.SOCK_STREAM
    )

    if not addresses:
        raise ValueError("Hostname resolution failed")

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
            raise ValueError(
                "Only HTTP/HTTPS resources are allowed"
            )

        if parts.username or parts.password:
            raise ValueError("URL credentials rejected")

        check_public_host(parts.hostname)

        request = urllib.request.Request(
            current,
            headers={
                "User-Agent": "SVG-Converter/4.0",
                "Accept": "*/*"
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
                raise ValueError(
                    "Redirect without Location"
                )

            current = urljoin(current, location)
            continue

        with response:
            final_parts = urlsplit(response.geturl())

            if final_parts.scheme not in ("http", "https"):
                raise ValueError("Invalid redirect scheme")

            check_public_host(final_parts.hostname)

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
            local_path.relative_to(
                Path.cwd().resolve()
            )
        except ValueError:
            raise ValueError(
                "Local path outside repository rejected"
            )

        if not local_path.is_file():
            raise FileNotFoundError(
                "Resource not found: " + ref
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

if original_root.tag.split("}")[-1] != "svg":
    raise ValueError("Input is not an SVG document")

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


RTL_CLASSES = {"R", "AL"}
LTR_CLASSES = {"L"}


def text_direction(text, fallback="ltr"):
    for char in text:
        bidi = unicodedata.bidirectional(char)

        if bidi in RTL_CLASSES:
            return "rtl"

        if bidi in LTR_CLASSES:
            return "ltr"

    return fallback


def collect_text(element):
    parts = []

    if element.text:
        parts.append(element.text)

    for child in element:
        parts.append(collect_text(child))

        if child.tail:
            parts.append(child.tail)

    return "".join(parts)


def has_explicit_direction(element):
    if element.get("direction") is not None:
        return True

    style = element.get("style", "")

    return any(
        item.strip().startswith("direction:")
        for item in style.split(";")
    )


def create_direction_svg(direction):
    root = copy.deepcopy(original_root)
    root.set("direction", direction)

    for element in root.iter():
        tag = element.tag.split("}")[-1]

        if tag != "text":
            continue

        content = collect_text(element)

        if not content.strip():
            continue

        if has_explicit_direction(element):
            continue

        detected = text_direction(content, direction)
        element.set("direction", detected)

    data = ET.tostring(
        root,
        encoding="utf-8",
        xml_declaration=True
    )

    path = OUTPUT / f"converted-{direction}.svg"
    path.write_bytes(data)

    return path


rtl_svg = create_direction_svg("rtl")
ltr_svg = create_direction_svg("ltr")

print("Created RTL and LTR SVG")
print("Embedded resources:", downloaded)


version = os.environ.get("SVG_VERSION", "SVG 1.1")
output_format = os.environ.get("OUTPUT_FORMAT", ".png")
api = os.environ.get("VECTOR_API", "I didn't choose this")

(OUTPUT / "metadata.txt").write_text(
    f"SVG version: {version}\n"
    f"Output: {output_format}\n"
    f"Vector API: {api}\n"
    f"Embedded resources: {downloaded}\n",
    encoding="utf-8"
)


def render_svg(svg_path, destination):
    subprocess.run(
        [
            "inkscape",
            str(svg_path),
            "--export-filename",
            str(destination)
        ],
        check=True
    )

    if not destination.is_file():
        raise RuntimeError(
            "Inkscape did not create output"
        )


def render_raster(svg_path, direction):
    png_path = OUTPUT / f"temp-{direction}.png"
    render_svg(svg_path, png_path)

    with Image.open(png_path) as source:
        image = source.copy()

    if output_format == ".png":
        destination = OUTPUT / f"converted-{direction}.png"
        image.save(destination, format="PNG")

    elif output_format == ".jpg":
        destination = OUTPUT / f"converted-{direction}.jpg"
        image.convert("RGB").save(
            destination,
            format="JPEG",
            quality=95
        )

    elif output_format == ".gif":
        destination = OUTPUT / f"converted-{direction}.gif"
        image.convert("RGBA").save(
            destination,
            format="GIF"
        )

    png_path.unlink(missing_ok=True)


if output_format in (".png", ".jpg", ".gif"):
    render_raster(rtl_svg, "rtl")
    render_raster(ltr_svg, "ltr")

elif output_format == "XML android vector drawable":
    for element in original_root.iter():
        if element.tag.split("}")[-1] == "image":
            raise ValueError(
                "Android VectorDrawable does not support raster images."
            )

    tool_dir = Path("/tmp/svg2vd")

    subprocess.run(
        [
            "git",
            "clone",
            "--depth",
            "1",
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

    jars = [
        jar for jar in
        (tool_dir / "build" / "libs").glob("*.jar")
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
                "Text-to-path conversion failed"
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
                "java",
                "-jar",
                str(converter_jar),
                "-f",
                str(path_svg),
                str(destination_dir)
            ],
            check=True
        )
                  xml_files = list(
                      destination_dir.glob("*.xml")
                  )

                  if not xml_files:
                      raise RuntimeError(
                          "VectorDrawable XML not generated"
                      )

                  final_xml = OUTPUT / (
                      f"converted-{direction}.xml"
                  )

                  xml_files[0].replace(final_xml)

                  if not final_xml.is_file():
                      raise RuntimeError(
                          "Final VectorDrawable XML was not created"
                      )

                  path_svg.unlink(missing_ok=True)

                  print(
                      f"Android VectorDrawable created: {direction}"
                  )

          else:
              raise ValueError(
                  "Unsupported output format: " + output_format
              )

          print("Conversion completed successfully")
