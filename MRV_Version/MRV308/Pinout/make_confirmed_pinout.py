import json,csv,re,hashlib
from pathlib import Path
b=Path(__file__).parent
r=b.parents[2]
j=json.loads((b/'MRV308.fpgamap.json').read_text(encoding='utf-8-sig'))
rows=[]
connections=[c for c in j['Connections'] if c['Status']=='confirmed']
measured={}
for c in connections:
 for x,y in [(c['From'],c['To']),(c['To'],c['From'])]:
  if x['Component']=='U1':measured.setdefault(x['Pin'],[]).append((y['Key'],c.get('Note','')))
package={x['FPGA_ball']:x for x in csv.DictReader((b/'fpga_measured_connections_with_package.csv').open(encoding='utf-8-sig'))}
def add(ball,signal,group,direction,endpoints,evidence,notes=''):
 rows.append({'FPGA_U1_ball':ball,'bank':package.get(ball,{}).get('Bank','B1' if group=='JTAG' or ball=='J3' else ''),'signal':signal,'group':group,'direction_at_FPGA':direction,'connected_to':endpoints,'evidence':evidence,'notes':notes})
phy_signals=[('RXC',27,'input','M1','M2'),('RXCTL',26,'input','B1','K2'),('RXD0',25,'input','C2','K1'),('RXD1',24,'input','C1','L2'),('RXD2',23,'input','D2','L1'),('RXD3',22,'input','D1','L3'),('TXC',20,'output','F2','N1'),('TXCTL',19,'output','F1','N2'),('TXD0',18,'output','G2','P1'),('TXD1',17,'output','G1','P2'),('TXD2',16,'output','J2','R1'),('TXD3',15,'output','J1','T2')]
for sig,pin,d,p0,p1 in phy_signals:
 for phy,ball in [('U6',p0),('U7',p1)]:
  assert (phy+'.'+str(pin)) in [x for x,_ in measured[ball]]
  add(ball,sig,'Ethernet '+phy,d,phy+'.'+str(pin),'continuity + PHY pinout'+(' + DHCP/ARP/UDP + PHY loopback' if phy=='U6' else ''),'U6 is first tested RJ / MDIO 2; second RJ data transfer not separately tested' if phy=='U6' else 'Connection and pin function established; separate second RJ link test not performed')
add('E1','CLKOUT 25 MHz','Clock','input','U6.35','continuity + PHY clock register + running FPGA PLL/DHCP test','RTL port name clk_125mhz is historical; physical input is 25 MHz')
for ball,sig,d,e,proof,n in [
 ('M6','SPI SCK','input','U5.11 PA5; J6.9; U26.6 (Flash SCK)','continuity + MCU SPI0 configuration + live capture + Pico/FPGA SPI test','SPI bus shared with external Flash'),
 ('L6','SPI MOSI','input','U5.13 PA7; J6.7; U26.5 (Flash SI)','continuity + MCU firmware + live capture + Pico/FPGA SPI test',''),
 ('N5','SPI MISO','output/tri-state','U5.12 PA6; J6.3; U26.2 (Flash SO)','continuity + live capture + FPGA status readout','Shared with Flash SO; selected devices must release MISO when inactive'),
 ('P8','FPGA /CS','input','U5.10 PA4','continuity + MCU routines 0x0800671A/0x08006792','Factory protocol; custom diagnostic SPI used an idle gap instead of this pin'),
 ('N3','MCU USART0_TX line','MCU drives this net','U5.19 PA9; J6.6','continuity + MCU USART registers + captured UART 115200 8N1','Identifies MCU TX; original FPGA UART receiver behavior is not reconstructed'),
 ('L4','MCU USART0_RX line','not established for FPGA','U5.20 PA10; J6.8','continuity + MCU USART0_RX configuration','No confirmed FPGA UART transmission test on this net'),
 ('H2','DATA0 configuration','input during PS configuration','U5.2 PF0','continuity + SL2-12E-F256 pinout + MCU GPIO configuration','User function after configuration not assigned'),
 ('H5','nCONFIG','input','U5.3 PF1','continuity + SL2-12E-F256 pinout + MCU GPIO configuration','Active low; pull-up noted in map'),
 ('H1','DCLK / shared PHY MDC','input in board PS mode','U5.25 PB4; U6.13 MDC; U7.13 MDC','continuity + package pinout + verified MDIO through MCU PB4','MDC transaction on this net verified without interrupting FPGA test')
]:
 assert ball in measured
 add(ball,sig,'MCU / configuration',d,e,proof,n)
for ball,comp,pin in [('D3','U15',12),('A3','U15',13),('B3','U15',14),('A4','U15',15),('B4','U25',14),('A5','U25',15),('B5','U25',16),('A6','U25',17),('B6','U25',18)]:
 assert comp+'.'+str(pin) in [x for x,_ in measured[ball]]
 add(ball,'74HC245 connected channel','Buffer wiring','not established',comp+'.'+str(pin),'confirmed continuity in RX708_3.fpgamap.json','HUB75 RGB/address/CLK/LAT/OE assignment not established')
add('A2','S1/D1/J9 shared resistive network','Board control','not established','S1.3; J9.2 via R24; J9.5 via R20; D1.K via resistor network','confirmed continuity; resistor paths kept distinct','Logical function not established; these endpoints are not all direct shorts')
for ball,sig,d in [('H3','TCK','input'),('J5','TMS','input'),('H4','TDI','input'),('J4','TDO','output')]:
 add(ball,sig,'JTAG',d,'USB-Blaster JTAG chain (board connector pad numbers not assigned)','SL2-12E-F256 package table + successful IDCODE/program/full readback','Do not transfer development-board connector numbering to MRV308')
assert j['PinNotes']['U1.J3']['Status']=='confirmed' and j['PinNotes']['U1.J3']['Note']=='GND'
add('J3','nCE tied LOW','Configuration strap','input held low','GND','confirmed continuity note + SL2-12E-F256 nCE package function','This is nCE strapped to GND, not a dedicated power ground ball')
assert len(rows)==len({x['FPGA_U1_ball'] for x in rows})==49
out=b/'FPGA_CONFIRMED_PINOUT.csv'
with out.open('w',newline='',encoding='utf-8-sig') as f:
 w=csv.DictWriter(f,fieldnames=list(rows[0]));w.writeheader();w.writerows(rows)
(b/'FPGA_CONFIRMED_PINOUT.json').write_text(json.dumps({'board':'MRV308','fpga':'U1 SL2-12E-8F256C','map_updated_at':j['UpdatedAt'],'map_sha256':hashlib.sha256((b/'MRV308.fpgamap.json').read_bytes()).hexdigest(),'positions_follow_current_map':True,'pins':rows,'excluded':['Unmapped SDRAM/HUB75 functions','E2 GND(?) ambiguous note','F4/H14/MSEL board routing not measured','Archived connections']},indent=2,ensure_ascii=False),encoding='utf-8')
print('VERIFIED_PINOUT_ROWS',len(rows),'BOARD_MEASURED',len(measured),'JTAG_PACKAGE_AND_FUNCTIONAL',4,'NCE_GROUND_STRAP',1)
print(out)
