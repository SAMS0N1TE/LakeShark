"""Build, sign and publish store apps into a site folder.

    python app-sdk/catalog.py --key STORE.pem --site SITE_DIR [app-sdk/apps/<name> ...]

Each app folder has its C files and an app.json with "category",
"description", optionally "group" (the HOME tab: radio, field, system or
user; lap.py compiles it in); for work in progress "status": "wip"; and optionally "thumb", "screens" and "clip" (site paths). Writes SITE_DIR/apps/files/<id>-<version>.lap and rewrites
SITE_DIR/apps/catalog.json from what the files themselves say, so the store
never lists a name, size or checksum the board would disagree with.

Each entry carries "updated", the UTC time its version first appeared: kept
from the previous catalog when the id and version match, else the build time.
The previous catalog is SITE_DIR/apps/catalog.json, or --previous (a file or a
URL, e.g. https://terminalbay.com/apps/catalog.json when signing into a
scratch --site). The website's store sorts by it.
"""
import argparse, hashlib, json, os, sys, tempfile, time, urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'tools'))
import all_apps  # noqa: E402
import lap  # noqa: E402

CATEGORIES = {'games', 'tools', 'radio', 'maps', 'utilities'}


def previous_dates(src):
    """(id, version) -> "updated" from an earlier catalog; empty when there is none."""
    try:
        if src.startswith(('http://', 'https://')):
            req = urllib.request.Request(src, headers={'User-Agent': 'lakeshark-catalog'})
            cat = json.loads(urllib.request.urlopen(req, timeout=30).read().decode('utf-8'))
        elif os.path.exists(src):
            cat = json.load(open(src, encoding='utf-8'))
        else:
            return {}
    except (OSError, ValueError) as e:
        sys.exit('previous catalog %s: %s' % (src, e))
    return {(e.get('id'), e.get('version')): e['updated'] for e in cat.get('apps', []) if e.get('updated')}


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--key', required=True, help='store signing key (PEM, outside any repository)')
    ap.add_argument('--site', required=True, help='site folder; apps/ is written inside it')
    ap.add_argument('--min-firmware', default='2.18.0')
    ap.add_argument('--previous', help='earlier catalog (file or URL) whose "updated" times are kept; '
                                       'default SITE_DIR/apps/catalog.json')
    ap.add_argument('apps', nargs='*')
    a = ap.parse_args()
    now = time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())
    dates = previous_dates(a.previous or os.path.join(a.site, 'apps', 'catalog.json'))
    here = os.path.dirname(os.path.abspath(__file__))
    dirs = a.apps or sorted(os.path.join(here, 'apps', d) for d in os.listdir(os.path.join(here, 'apps')))
    if all_apps.table(all_apps.look(dirs)): sys.exit('nothing signed: an app does not build for the board')
    out_dir = os.path.join(a.site, 'apps', 'files')
    os.makedirs(out_dir, exist_ok=True)
    entries = []
    with tempfile.TemporaryDirectory() as tmp:
        for d in dirs:
            meta = json.load(open(os.path.join(d, 'app.json'), encoding='utf-8'))
            if meta.get('category') not in CATEGORIES:
                sys.exit('%s: category must be one of %s' % (d, sorted(CATEGORIES)))
            built = os.path.join(tmp, os.path.basename(d) + '.lap')
            lap.build(d, built)
            lap.sign(built, a.key)
            data = open(built, 'rb').read()
            m = lap.Elf(data).manifest
            if not m.get('signature_present'):
                sys.exit('%s: signing did not take' % d)
            name = '%s-%s.lap' % (m['id'], m['version'])
            open(os.path.join(out_dir, name), 'wb').write(data)
            entries.append({
                'id': m['id'], 'name': m['name'], 'sub': m['sub'], 'version': m['version'],
                'updated': dates.get((m['id'], m['version']), now),
                'author': m['author'], 'category': meta['category'], 'group': m.get('group', ''),
                'color': m['color'], 'caps': m['flags'],   # LAP_CAP_* bits: the board's STORE shows them as USES
                'icon_art': m['icon_art'], 'description': meta.get('description', ''),
                'size': len(data), 'sha256': hashlib.sha256(data).hexdigest(), 'signed': True,
                'file': 'apps/files/' + name, 'min_firmware': a.min_firmware,
            })
            if m.get('icon_px'):                 # LAP_ICON_PX: the store shows the tile in colour
                entries[-1]['icon_px'] = m['icon_px']
            if meta.get('needs'):                # the board's STORE marks the app on a board without it
                entries[-1]['hardware'] = lap.hardware(meta['needs'])
            if meta.get('status') == 'wip':      # the store badges it EARLY ACCESS
                entries[-1]['status'] = 'wip'
            for k in ('license', 'ai', 'third_party', 'references'):    # the page's Details, when app.json has them
                if meta.get(k) and not (k == 'ai' and not meta[k].get('use')):
                    entries[-1][k] = meta[k]
            for k in ('thumb', 'screens', 'clip'):  # the app page's pictures, paths in the site
                if meta.get(k):
                    entries[-1][k] = meta[k]
            print('%-8s %-6s %6d B  %s' % (m['id'], m['version'], len(data), name))
    cat = {'schema': 1, 'generated': now, 'apps': entries}
    open(os.path.join(a.site, 'apps', 'catalog.json'), 'w', encoding='utf-8', newline='\n').write(json.dumps(cat, indent=1) + '\n')
    print('catalog: %d apps' % len(entries))


if __name__ == '__main__':
    main()
