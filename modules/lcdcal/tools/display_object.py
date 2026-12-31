"""Package the freestanding LCD callback, rejecting unresolved dependencies."""
from pathlib import Path
import sys
from elftools.elf.elffile import ELFFile

with open(sys.argv[1], 'rb') as source:
    elf = ELFFile(source)
    body = elf.get_section_by_name('.text.lcd')
    if elf['e_machine'] != 'EM_ARM' or not body or elf.get_section_by_name('.rel.text.lcd'):
        raise ValueError('expected self-contained ARM LCD callback')
    symbols = elf.get_section_by_name('.symtab')
    entry, = symbols.get_symbol_by_name('lcd_curve')
    event, = symbols.get_symbol_by_name('lcd_event')
    event_offset = event['st_value'] & ~1
    state, = symbols.get_symbol_by_name('lcd_display_state')
    data = body.data()
    offset = state['st_value']
    if entry['st_value'] != 1 or offset % 4 or data[offset:offset+4] != bytes(4):
        raise ValueError('unexpected LCD callback layout')
    data += bytes(-len(data) % 4)
    Path(sys.argv[2]).write_text(
        f'enum {{ LCD_STATE_OFFSET = {offset}, LCD_EVENT_OFFSET = {event_offset} }};\n'
        'static const unsigned char lcd_curve_code[] = {' +
        ','.join(map(str, data)) + '};\n')
