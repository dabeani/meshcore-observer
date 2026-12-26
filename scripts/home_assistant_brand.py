"""Draws the icon and the logo of the Home Assistant integration (LOCAL ADDITION).

    python3 scripts/home_assistant_brand.py      needs rsvg-convert (brew install librsvg)

Home Assistant 2026.3 and newer reads them from the folder brand/ of the integration.
Sizes: https://github.com/home-assistant/brands (icon 256/512 square, logo 128..256 / 256..512 high)
"""
import os
import subprocess

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TARGET = os.path.join(ROOT, "homeassistant", "custom_components", "meshcore_observer", "brand")

# A repeater in the middle, its radio waves, and the nodes it connects.
ICON = """
<defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#2f9bff"/><stop offset="1" stop-color="#1546b8"/></linearGradient></defs>
<rect width="256" height="256" rx="58" fill="url(#g)"/>
<g stroke="#fff" stroke-width="11" stroke-linecap="round" fill="none">
<path d="M128 128 L58 70 M128 128 L198 70 M128 128 L128 210" stroke-opacity=".75"/>
<path d="M88.4 155.7 A48.3 48.3 0 0 1 81.4 115.5 M167.6 155.7 A48.3 48.3 0 0 0 174.6 115.5 M103.9 86.2 A48.3 48.3 0 0 1 152.1 86.2"/>
</g>
<g fill="#fff"><circle cx="58" cy="70" r="19"/><circle cx="198" cy="70" r="19"/><circle cx="128" cy="210" r="19"/></g>
<circle cx="128" cy="128" r="28" fill="#fff"/><circle cx="128" cy="128" r="13" fill="#ffb224"/>
"""
LOGO = """<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {w} 256">{icon}
<g font-family="Helvetica Neue, Helvetica, Arial, sans-serif" fill="{text}">
<text x="292" y="122" font-size="118" font-weight="700">MeshCore</text>
<text x="296" y="222" font-size="84" font-weight="400" fill="{second}">Observer</text></g></svg>"""


def draw(name, svg, height):
    subprocess.run(["rsvg-convert", "-h", str(height), "-o", os.path.join(TARGET, name)], input=svg.encode(), check=True)


if __name__ == "__main__":
    os.makedirs(TARGET, exist_ok=True)
    icon = f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256">{ICON}</svg>'
    for prefix, text, second in (("", "#14213a", "#1f6fd6"), ("dark_", "#ffffff", "#6bb4ff")):
        logo = LOGO.format(w=870, icon=ICON, text=text, second=second)
        for size, height in (("", 256), ("@2x", 512)):
            if not prefix:  # the icon has its own background and suits both
                draw(f"icon{size}.png", icon, height)
            draw(f"{prefix}logo{size}.png", logo, height)
