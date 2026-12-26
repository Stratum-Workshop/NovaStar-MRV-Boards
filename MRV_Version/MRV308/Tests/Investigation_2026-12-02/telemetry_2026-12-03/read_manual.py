from pathlib import Path
import urllib.request
from pypdf import PdfReader
b=Path(__file__).parent
p=b/'GD32F3x0_User_Manual_Rev3.3.pdf'
if not p.exists():urllib.request.urlretrieve('https://www.gd32mcu.com/data/documents/userManual/GD32F3x0_User_Manual_Rev3.3.pdf',p)
(b/'GD32F3x0_User_Manual_Rev3.3.txt').write_text('\n'.join(x.extract_text() or '' for x in PdfReader(p).pages),encoding='utf-8')
print('MANUAL_SAVED',p.stat().st_size)
