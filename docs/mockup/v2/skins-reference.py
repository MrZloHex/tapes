import re, sys
P = './'
base = open(P + 'canvas/project/DemoStudio.dc.html', encoding='utf-8').read()

def once(s, a, b):
    assert s.count(a) == 1, (s.count(a), a[:80])
    return s.replace(a, b)

# class hooks (no effect on the base look)
base = once(base, '<div class="m" style="display: flex; align-items: baseline; gap: 10px; height: 32px', '<div class="m lcd" style="display: flex; align-items: baseline; gap: 10px; height: 32px')
base = once(base, '<div style="display: flex; align-items: flex-end; justify-content: space-between">\n<span class="m" style="font-size: 56px', '<div class="lcdw" style="display: flex; align-items: flex-end; justify-content: space-between">\n<span class="m" style="font-size: 56px')
base = once(base, '<div style="position: relative; width: 1440px; height: 900px;', '<div class="app" style="position: relative; width: 1440px; height: 900px;')
base = once(base, '<div style="height: 48px; flex: none; display: flex; align-items: center; gap: 14px', '<div class="tb" style="height: 48px; flex: none; display: flex; align-items: center; gap: 14px')
base = once(base, '<div style="height: 24px; flex: none; display: flex; align-items: center; gap: 12px; padding: 0 12px; background: #2B2D31', '<div class="sb" style="height: 24px; flex: none; display: flex; align-items: center; gap: 12px; padding: 0 12px; background: #2B2D31')

FONT_LINK = '<link rel="stylesheet" href="https://fonts.googleapis.com/css2?family=Inter:wght@400;500;600;700&family=JetBrains+Mono:wght@400;500&display=swap">'
TREND = "rec ? '#FFAF00' : '#E2E3E7') });"
TITLE = 'Demo · studio look'
SUB = 'The same working demo in the look of a music studio program. Each setting sits next to the control it belongs to.'
for a in (FONT_LINK, TREND, TITLE, SUB):
    assert base.count(a) == 1, a[:60]

SKINS = {
 'DemoLight': dict(
  title='Demo · light desk', sub='The same demo in a light look: warm paper greys, one burnt-orange accent.',
  fonts='family=DM+Sans:wght@400;500;600;700&family=DM+Mono:wght@400;500', sans="'DM Sans'", mono="'DM Mono'",
  wave='#55514A', hatch='rgba(0,0,0,0.05)',
  map={'#FFAF00':'#C2410C','#8B8E96':'#6E6A62','#E2E3E7':'#1F1E1B','#0E0F11':'#B5B0A6','#3C3F46':'#E3DFD7','#F2555A':'#D12F36',
       '#17181B':'#FFFFFF','#4CC38A':'#17885A','#15161A':'#FFFFFF','#4A4D55':'#BEB9AF','#FF7A1A':'#A16207','#121316':'#DAD6CE',
       '#2B2D31':'#E9E6DF','#B9BCC4':'#4A4741','#303238':'#DEDAD2','#C3C6CE':'#3A3833','#1C1D20':'#E4E0D8','#000000':'#8E897F',
       '#565B66':'#CFCAC0','#62656D':'#A39E94','#26272B':'#F7F6F3','#1B1C1F':'#D6D2CA','#4A3A12':'#F6D9C8','#6A2A2C':'#F3C9CB',
       '#6CB6FF':'#1D6FD1','#33363D':'#E7E3DB','#AEB4C0':'#55514A','#D93D42':'#D12F36','#6F727A':'#9A958B','#1E1F23':'#F1EEE8',
       '#222327':'#ECE9E3','#40181A':'#F2CFD0','#3A3312':'#EFE4B0','#16301F':'#CBE6D6','#E8C547':'#D4A400','#C89A2A':'#9A5A1A',
       '#5A2023':'#D9777B','#6A2327':'#F3C9CB'},
  css='''
.pn{box-shadow:0 1px 2px rgba(60,50,30,0.10)}
.ddm{box-shadow:0 8px 24px rgba(60,50,30,0.28)}
.app{box-shadow:0 12px 40px rgba(60,50,30,0.25)}
'''),
 'DemoDeck': dict(
  title='Demo · tape deck', sub='The same demo as recorder hardware: dark metal, cream lettering, orange keys, LCD counters.',
  fonts='family=Barlow+Semi+Condensed:wght@400;500;600;700&family=Share+Tech+Mono', sans="'Barlow Semi Condensed'", mono="'Share Tech Mono'",
  wave='#D8D3C4', hatch='rgba(255,255,255,0.03)', size='13px',
  map={'#FFAF00':'#FF6A1F','#8B8E96':'#948F82','#E2E3E7':'#E8E3D5','#0E0F11':'#050505','#3C3F46':'#3D3E40','#F2555A':'#FF4A3D',
       '#17181B':'#0C0C0C','#4CC38A':'#6BD66B','#15161A':'#1A0D05','#4A4D55':'#55554F','#FF7A1A':'#FFC53D','#121316':'#080808',
       '#2B2D31':'#252627','#B9BCC4':'#C4BFB1','#303238':'#2E2F30','#C3C6CE':'#D9D4C4','#1C1D20':'#1B1B1C','#565B66':'#5B5B58',
       '#62656D':'#6B6860','#26272B':'#2A2B2C','#1B1C1F':'#1A1A1B','#4A3A12':'#4A2410','#6CB6FF':'#7FD4FF','#33363D':'#343536',
       '#AEB4C0':'#B9B4A6','#6F727A':'#77736A','#1E1F23':'#141414','#222327':'#1C1C1C','#C89A2A':'#FF6A1F'},
  css='''
.app{background:linear-gradient(180deg,#262728,#151516) !important;border-radius:14px !important;box-shadow:inset 0 1px 0 rgba(255,255,255,0.12),0 24px 60px rgba(0,0,0,0.7)}
.tb{background:linear-gradient(180deg,#363738,#262728) !important}
.sb{background:linear-gradient(180deg,#262728,#1C1C1D) !important}
.pn{background:linear-gradient(180deg,#303132,#252627);border-radius:6px;box-shadow:inset 0 1px 0 rgba(255,255,255,0.08)}
.ph{background:transparent;box-shadow:0 1px 0 rgba(255,255,255,0.06);letter-spacing:0.16em;font-size:11px;color:#D9D4C4}
.lb{letter-spacing:0.12em}
.btn,.ib{border-radius:3px;text-transform:uppercase;letter-spacing:0.07em;box-shadow:inset 0 1px 0 rgba(255,255,255,0.18),inset 0 -2px 0 rgba(0,0,0,0.38),0 1px 2px rgba(0,0,0,0.7)}
.btn:active,.ib:active{transform:translateY(1px);box-shadow:inset 0 2px 3px rgba(0,0,0,0.6)}
.sg{padding:2px;border-radius:3px}
.sg button{border-radius:2px;text-transform:uppercase;letter-spacing:0.06em;box-shadow:inset 0 1px 0 rgba(255,255,255,0.14),inset 0 -1px 0 rgba(0,0,0,0.3)}
.led{border-radius:50% !important;box-shadow:0 0 0 1px #050505,inset 0 1px 0 rgba(255,255,255,0.35)}
.lane,.cell,.fld,.ddb{box-shadow:inset 0 2px 5px rgba(0,0,0,0.7)}
.lcd,.lcdw{background:#A9B59B !important;border:2px solid #050505 !important;border-radius:4px !important;box-shadow:inset 0 2px 6px rgba(0,0,0,0.45)}
.lcdw{padding:6px 12px 4px}
.lcd,.lcd *,.lcdw,.lcdw *{color:#18210F !important}
.ddm{background:#2E2F30}
'''),
 'DemoClassic': dict(
  title='Demo · classic editor', sub='The same demo as a classic sound editor: navy panels, green waveforms, yellow cursor.',
  fonts='family=IBM+Plex+Sans:wght@400;500;600;700&family=IBM+Plex+Mono:wght@400;500', sans="'IBM Plex Sans'", mono="'IBM Plex Mono'",
  wave='#45E07A', hatch='rgba(120,170,255,0.05)',
  map={'#FFAF00':'#4FD1FF','#8B8E96':'#7C8BA1','#E2E3E7':'#DCE6F2','#0E0F11':'#060A11','#3C3F46':'#2A3A52','#F2555A':'#FF5D6C',
       '#17181B':'#060B14','#4CC38A':'#3EE08F','#15161A':'#04121C','#4A4D55':'#3A4A62','#FF7A1A':'#FFB347','#121316':'#050911',
       '#2B2D31':'#172335','#B9BCC4':'#A9B8CC','#303238':'#1D2C44','#C3C6CE':'#BFD0E6','#1C1D20':'#142033','#565B66':'#3C5270',
       '#62656D':'#56657B','#26272B':'#111B2B','#1B1C1F':'#0B121E','#4A3A12':'#0E3A4D','#6CB6FF':'#FFD23F','#33363D':'#1B2A40',
       '#AEB4C0':'#45E07A','#6F727A':'#5E6E86','#1E1F23':'#0C1422','#222327':'#101A2A','#C89A2A':'#2C9CC4'},
  css='''
.pn,.btn,.ib,.sg,.sg button,.fld,.ddb,.ddm,.cell,.lane,.mk,.hb{border-radius:2px}
.app{border-radius:4px !important}
.ph{background:linear-gradient(90deg,#22355A,#16243A);letter-spacing:0.06em}
.btn,.ib{box-shadow:inset 0 1px 0 rgba(255,255,255,0.10)}
'''),
 'DemoL400': dict(
  title='Demo · Pearlcorder L400', sub='Styled after the recorder itself: champagne body, dark top band, grey LCD windows.',
  fonts='family=Jost:wght@400;500;600;700&family=Share+Tech+Mono', sans="'Jost'", mono="'Share Tech Mono'",
  wave='#3A3D35', hatch='rgba(0,0,0,0.06)', size='13px',
  map={'#FFAF00':'#1F3BB3','#8B8E96':'#77705F','#E2E3E7':'#24231F','#0E0F11':'#9A917D','#3C3F46':'#D2C8B2','#F2555A':'#C8281E',
       '#17181B':'#C6CBBB','#4CC38A':'#1E7F6E','#15161A':'#F4F0E6','#4A4D55':'#A9A08C','#FF7A1A':'#B8610A','#121316':'#B7BDAE',
       '#2B2D31':'#DDD4C0','#B9BCC4':'#4A463C','#303238':'#E9E2D2','#C3C6CE':'#4A463C','#1C1D20':'#D6CDB9','#000000':'#6F6857',
       '#565B66':'#A9AE9E','#62656D':'#A39B88','#26272B':'#E9E2D2','#1B1C1F':'#D5CBB6','#4A3A12':'#AEB7D6','#6A2A2C':'#E3B5AE',
       '#6CB6FF':'#C2410C','#33363D':'#B7BCAC','#AEB4C0':'#3A3D35','#D93D42':'#C8281E','#6F727A':'#8F8877','#1E1F23':'#D0D4C6',
       '#222327':'#B8BDAD','#40181A':'#D3B3AA','#3A3312':'#CFC79E','#16301F':'#AEBDAE','#E8C547':'#B8860B','#C89A2A':'#77705F',
       '#5A2023':'#D98A82','#6A2327':'#E3B5AE'},
  rootbg='#BDB5A4',
  css="""
header .d{color:#4F4A3F}
.app{background:linear-gradient(180deg,#E0D7C4,#CFC5AF) !important;border-radius:18px !important;border-color:#8E8572 !important;box-shadow:inset 0 1px 0 rgba(255,255,255,0.7),0 18px 50px rgba(40,30,10,0.35)}
.tb{background:linear-gradient(180deg,#3B3A38,#252423) !important;color:#EDE7DA;border-bottom-color:#141413 !important}
.tb .d{color:#B5AE9E}
.tb .ib{color:#24231F}
.tb > span:first-child{color:#EDE7DA !important}
.tb > span:first-child svg{stroke:#EDE7DA}
.sb{background:transparent !important}
.pn{background:linear-gradient(180deg,#EEE8DA,#E3DBC8);border-radius:8px;box-shadow:inset 0 1px 0 rgba(255,255,255,0.8),0 1px 2px rgba(60,45,20,0.18)}
.ph{background:transparent;border-radius:7px 7px 0 0;letter-spacing:0.16em;font-weight:500;color:#5A5548}
.lb{letter-spacing:0.12em;font-weight:500}
.btn,.ib{border-radius:5px;box-shadow:inset 0 1px 0 rgba(255,255,255,0.75),inset 0 -1px 0 rgba(90,70,30,0.25),0 1px 2px rgba(60,45,20,0.35)}
.btn:active,.ib:active{transform:translateY(1px);box-shadow:inset 0 1px 3px rgba(60,45,20,0.5)}
.sg{border-radius:5px}
.sg button{border-radius:4px}
.lane,.cell,.fld,.ddb{box-shadow:inset 0 1px 3px rgba(30,35,20,0.35)}
.lcd,.lcdw{background:#B4BAA9 !important;border:2px solid #2A2927 !important;border-radius:4px !important;box-shadow:inset 0 2px 5px rgba(20,25,10,0.35)}
.lcdw{padding:6px 12px 4px}
.lcd,.lcd *,.lcdw,.lcdw *{color:#23261F !important}
.ddm{background:#F1ECDF;box-shadow:0 8px 24px rgba(60,45,20,0.35)}
"""),
}

ARC = 'M10.69 33.31A16 16 0 1 1 33.31 33.31'
def knob_light(d, r):
    return ('<circle cx="22" cy="23" r="13.5" fill="#B5B0A6" opacity="0.5"></circle><circle cx="22" cy="22" r="13.5" fill="#FFFFFF" stroke="#B5B0A6"></circle>'
            '<path d="' + ARC + '" stroke="#DAD6CE" stroke-width="2"></path><path d="' + ARC + '" stroke="#C2410C" stroke-width="2" stroke-linecap="round" pathLength="100" stroke-dasharray="' + d + '"></path>'
            '<g transform="' + r + '"><circle cx="22" cy="13" r="2.2" fill="#C2410C"></circle></g>')
def knob_deck(d, r):
    return ('<defs><radialGradient id="kbM" cx="0.38" cy="0.3" r="0.9"><stop offset="0" stop-color="#8A8B8D"></stop><stop offset="0.55" stop-color="#3F4042"></stop><stop offset="1" stop-color="#19191A"></stop></radialGradient></defs>'
            '<path d="' + ARC.replace('16 16', '19 19').replace('10.69 33.31', '8.57 35.43').replace('33.31 33.31', '35.43 35.43') + '" stroke="#C4BFB1" stroke-width="2.4" pathLength="100" stroke-dasharray="0.9 9.01"></path>'
            '<circle cx="22" cy="23.5" r="14.5" fill="#000000" opacity="0.6"></circle>'
            '<circle cx="22" cy="22" r="14" fill="#1B1B1C" stroke="#6B6860" stroke-width="2" stroke-dasharray="1.1 1.1"></circle>'
            '<circle cx="22" cy="22" r="11.5" fill="url(#kbM)" stroke="#050505" stroke-width="0.8"></circle>'
            '<g transform="' + r + '"><path d="M22 20V9.5" stroke="#FF6A1F" stroke-width="2.4" stroke-linecap="round"></path></g>')
def knob_classic(d, r):
    return ('<path d="' + ARC + '" stroke="#2A3A52" stroke-width="1.5" pathLength="100" stroke-dasharray="1 3.5"></path>'
            '<path d="' + ARC + '" stroke="#4FD1FF" stroke-width="1.5" pathLength="100" stroke-dasharray="' + d + '"></path>'
            '<circle cx="22" cy="22" r="12" fill="#060B14" stroke="#4FD1FF" stroke-width="1.2"></circle><circle cx="22" cy="22" r="1.6" fill="#4FD1FF"></circle>'
            '<g transform="' + r + '"><path d="M22 20.5V10.5" stroke="#FFD23F" stroke-width="1.6"></path></g>')
def knob_l400(d, r):
    return ('<defs><radialGradient id="kbC" cx="0.4" cy="0.3" r="0.9"><stop offset="0" stop-color="#FBF7EC"></stop><stop offset="0.6" stop-color="#DCD2BC"></stop><stop offset="1" stop-color="#B7AC92"></stop></radialGradient></defs>'
            '<path d="' + ARC + '" stroke="#B7BDAE" stroke-width="2.5"></path><path d="' + ARC + '" stroke="#24231F" stroke-width="2.5" pathLength="100" stroke-dasharray="' + d + '"></path>'
            '<circle cx="22" cy="23" r="13" fill="#5A4A2A" opacity="0.35"></circle>'
            '<circle cx="22" cy="22" r="13" fill="#CFC5AF" stroke="#8E8572" stroke-width="1.6" stroke-dasharray="0.9 0.9"></circle>'
            '<circle cx="22" cy="22" r="10.8" fill="url(#kbC)" stroke="#9A917D" stroke-width="0.6"></circle>'
            '<g transform="' + r + '"><path d="M22 18V12.5" stroke="#24231F" stroke-width="2.2" stroke-linecap="round"></path></g>')

CASS = {
 'DemoLight': dict(pre=[], map={'#3B3B41':'#F6F4EF','#232327':'#E6E2DA','#5A5A62':'#8E897F','#1B1B1E':'#A39E94','#17110B':'#BEB9AF','#2B2B30':'#E3DFD7',
   '#4A4A52':'#A39E94','#0E0E10':'#CFCAC0','#8E8E96':'#8E897F','#3A3A40':'#77736A','#0B0B0D':'#2E2C28','#FFAF00':'#C2410C','#C9463D':'#C2410C',
   '#ECE6D4':'#FFFFFF','#B9B2A0':'#CFCAC0','#70707A':'#8E897F','#151517':'#4A4741','#33333A':'#8E897F','#E4E4E8':'#F4F2ED','#6E6E76':'#A39E94','#000000':'#5A554C'}),
 'DemoDeck': dict(pre=[], map={'#C9463D':'#FF6A1F','#FFAF00':'#FF6A1F','#ECE6D4':'#E8E3D5','#3B3B41':'#343536','#232327':'#161617'}),
 'DemoClassic': dict(pre=[('fill="#ECE6D4"', 'fill="#0A1524" stroke="#45E07A" stroke-width="1"'), ('<rect x="8" y="20" width="484" height="326" rx="16" fill="#000000" opacity="0.55"', '<rect x="8" y="20" width="484" height="326" rx="16" fill="#000000" opacity="0"')],
   map={'#3B3B41':'#0A1524','#232327':'#07101C','#5A5A62':'#45E07A','#FFFFFF':'#45E07A','#1B1B1E':'#0A1524','#17110B':'#0E2A1A','#2B2B30':'#0A1524',
   '#4A4A52':'#2C9C58','#0E0E10':'#050911','#8E8E96':'#2C9C58','#C9A46A':'#45E07A','#3A3A40':'#2C9C58','#0B0B0D':'#050911','#2A1C12':'#0C3320','#44301F':'#17603A',
   '#6B4C33':'#45E07A','#FFE9C8':'#B8FFD0','#7A5638':'#45E07A','#E9C9A4':'#FFD23F','#F6F4EE':'#10233B','#BDB9AE':'#0A1524','#8E8B82':'#4FD1FF','#A9A69C':'#2A6F8F',
   '#FFAF00':'#FFD23F','#DAD7CE':'#4FD1FF','#70707A':'#45E07A','#C9463D':'#2C9C58','#B9B2A0':'#2C9C58','#151517':'#07101C','#33333A':'#2C9C58',
   '#E4E4E8':'#45E07A','#6E6E76':'#1B6A3C','#8C8C94':'#1B6A3C','#D6D6DA':'#45E07A','#7C7C84':'#1B6A3C'}),
 'DemoL400': dict(pre=[], map={'#3B3B41':'#E6E1D3','#232327':'#CFC8B6','#5A5A62':'#8E8572','#1B1B1E':'#8E8572','#17110B':'#A9A08C','#2B2B30':'#D2C8B2','#4A4A52':'#9A917D',
   '#0E0E10':'#3A3835','#8E8E96':'#77705F','#3A3A40':'#6F6857','#0B0B0D':'#2A2927','#FFAF00':'#1F3BB3','#C9463D':'#1F3BB3','#ECE6D4':'#FBF9F3','#B9B2A0':'#C9C2B0',
   '#70707A':'#6F6857','#151517':'#3A3835','#33333A':'#8E8572','#E4E4E8':'#F2EEE4','#6E6E76':'#9A917D','#000000':'#3C3220'}),
}
KNOB = {'DemoLight': knob_light, 'DemoDeck': knob_deck, 'DemoClassic': knob_classic, 'DemoL400': knob_l400}
KNOB_RE = re.compile(r'(<svg aria-hidden="true" width="44" height="44" viewBox="0 0 44 44" fill="none">)(.*?)(</svg>)', re.S)

def build(name, k):
    s = base
    i = s.index('<svg role="img" aria-label="Small moving'); j = s.index('</svg>', i) + 6
    svg = s[i:j]; s = s[:i] + '@@SVG@@' + s[j:]
    cs = CASS[name]
    for a, b in cs['pre']:
        assert svg.count(a) == 1, a[:60]
        svg = svg.replace(a, b)
    svg = re.sub(r'#[0-9A-Fa-f]{6}\b', lambda m: cs['map'].get(m.group(0).upper(), m.group(0)), svg)
    knobs = []
    def kn(m):
        d = re.search(r'stroke-dasharray="(\{\{\w+\}\})"', m.group(2)).group(1); r = re.search(r'transform="(\{\{\w+\}\})"', m.group(2)).group(1)
        knobs.append(m.group(1) + KNOB[name](d, r) + m.group(3)); return '@@KNOB%d@@' % (len(knobs) - 1)
    s = KNOB_RE.sub(kn, s)
    assert len(knobs) == 4, len(knobs)
    s = s.replace(TREND, "rec ? '#FFAF00' : '@@WAVE@@') });")
    s = re.sub(r'#[0-9A-Fa-f]{6}\b', lambda m: k['map'].get(m.group(0).upper(), m.group(0)), s)
    s = s.replace('@@WAVE@@', k['wave']).replace('rgba(255,255,255,0.03)', k['hatch'])
    s = s.replace(FONT_LINK, FONT_LINK.replace('family=Inter:wght@400;500;600;700&family=JetBrains+Mono:wght@400;500', k['fonts']))
    s = s.replace("'JetBrains Mono'", k['mono']).replace('font-family: Inter,', 'font-family: ' + k['sans'] + ',')
    assert 'Inter' not in s.replace('Interface', ''), [m.start() for m in re.finditer('Inter', s)][:5]
    if k.get('size'):
        s = once(s, "Arial, sans-serif; font-size: 12px; line-height: 16px;", "Arial, sans-serif; font-size: " + k['size'] + "; line-height: 16px;")
    s = s.replace(TITLE, k['title']).replace(SUB, k['sub'])
    if k.get('rootbg'):
        mb = k['map']['#121316']
        s = once(s, 'padding: 40px 48px 44px; background: ' + mb, 'padding: 40px 48px 44px; background: ' + k['rootbg'])
        s = once(s, 'body{margin:0;background:' + mb + '}', 'body{margin:0;background:' + k['rootbg'] + '}')
    s = once(s, '</style>', k['css'] + '</style>')
    s = s.replace('@@SVG@@', svg)
    for n2, kb in enumerate(knobs):
        s = s.replace('@@KNOB%d@@' % n2, kb)
    open(P + 'canvas/project/' + name + '.dc.html', 'w', encoding='utf-8').write(s)

for name in (sys.argv[1:] or SKINS):
    build(name, SKINS[name])
print('SKINS_OK')
