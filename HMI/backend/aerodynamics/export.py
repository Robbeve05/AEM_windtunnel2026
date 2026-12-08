"""Headless, cross-platform chart and engineering-report exports."""

import csv
from pathlib import Path
from threading import Lock
from xml.sax.saxutils import escape

from ..measurements import save_json

_plot_lock = Lock()  # Matplotlib is not thread-safe across concurrent analyses.


def _csv(path, fields, rows):
    with path.open('w', newline='', encoding='utf-8') as stream:
        writer = csv.DictWriter(stream, fieldnames=fields, extrasaction='ignore')
        writer.writeheader()
        writer.writerows(rows)


# Report palette. Series colours match the HMI graph palette (HMI/theme.py, graph_series).
ACCENT = '#c8291e'
INK = '#1d1d1f'
SECONDARY = '#6e6e73'
RULE = '#d2d2d7'
PANEL = '#f5f5f7'
CAUTION_TEXT = '#8a5a00'
CAUTION_BACKGROUND = '#fff4d6'
SERIES = ('#c8291e', '#2f5f8f', '#1a8270', '#7a4fb5', '#9c6b2e', '#4a5d70')
COEFFICIENT_NAMES = dict(
    cl='Lift coefficient',
    cn='Normal-force coefficient',
    ca='Axial-force coefficient',
    cm='Pitching-moment coefficient (about moment reference)',
    cd='Drag coefficient',
)
SETTING_NAMES = dict(
    minimum_q_pa=('Minimum dynamic pressure', 'Pa'),
    minimum_samples_per_tap=('Minimum samples per tap', ''),
    max_reference_age_s=('Maximum reference age', 's'),
    moment_reference_x_c=('Moment reference x/c', ''),
)


def plot_cp(results, destination, *, format='png', title=True):
    from matplotlib.backends.backend_agg import FigureCanvasAgg
    from matplotlib.figure import Figure

    with _plot_lock:
        figure = Figure(figsize=(9, 4.2), layout='constrained')
        FigureCanvasAgg(figure)
        axis = figure.subplots()
        plotted = False
        for index, result in enumerate(results):
            for surface, style in (('upper', '-'), ('lower', '--')):
                points = sorted(
                    [p for p in result['cp'] if p['surface'] == surface and p['cp'] is not None], key=lambda p: p['x_c']
                )
                if not points:
                    continue
                label = f"{result['experiment_name']} | α {result['alpha_deg']:g}° | {surface} surface"
                if result['simulated']:
                    label += ' [SIM]'
                axis.errorbar(
                    [p['x_c'] for p in points],
                    [p['cp'] for p in points],
                    yerr=[p['cp_std'] or 0 for p in points],
                    fmt='o' + style,
                    color=SERIES[index % len(SERIES)],
                    label=label,
                    markersize=4,
                    linewidth=1.6,
                    elinewidth=0.9,
                    capsize=2,
                )
                plotted = True
        if not plotted:
            raise ValueError('No valid Cp values available for graph export')
        axis.set_xlim(0, 1)
        axis.invert_yaxis()  # Aerodynamic convention: suction (negative Cp) up.
        axis.axhline(0, color=RULE, linewidth=0.9, zorder=0)
        axis.set_xlabel('Normalized chord position x/c [−]', color=INK)
        axis.set_ylabel('Pressure coefficient Cp [−]', color=INK)
        axis.grid(True, color='#e8e8ed', linewidth=0.8)
        axis.set_axisbelow(True)
        for side in ('top', 'right'):
            axis.spines[side].set_visible(False)
        for side in ('left', 'bottom'):
            axis.spines[side].set_color(RULE)
        axis.tick_params(colors=SECONDARY, labelsize=9)
        figure.legend(fontsize=8, frameon=False, loc='outside lower center', ncols=2)
        if title:
            name = 'Cp distribution' if len(results) > 1 else results[0]['experiment_name']
            axis.set_title(
                name + '\nMeasured tap positions; piecewise-linear connections; error bars: Cp standard deviation',
                fontsize=10,
                color=INK,
            )
        figure.savefig(destination, format=format, dpi=180)


def _local_time(value):
    """ISO timestamp as local time with UTC offset, e.g. 2026-12-08 22:00:49 UTC+01:00."""
    from datetime import datetime

    try:
        moment = datetime.fromisoformat(str(value).replace('Z', '+00:00')).astimezone()
    except ValueError:
        return str(value)
    offset = moment.strftime('%z')
    return moment.strftime('%Y-%m-%d %H:%M:%S') + f' UTC{offset[:3]}:{offset[3:]}'


def _quantity(value, unit='', digits=4):
    if value is None:
        return 'Unavailable'
    return f'{value:.{digits}g} {unit}'.strip()


def report_pdf(result, metadata, destination, chart=None):
    """Engineering report in the style of a test-instrument certificate (A4, two pages)."""
    from matplotlib import get_data_path
    from reportlab.lib import colors
    from reportlab.lib.enums import TA_RIGHT
    from reportlab.lib.pagesizes import A4
    from reportlab.lib.styles import ParagraphStyle
    from reportlab.lib.units import mm
    from reportlab.pdfbase import pdfmetrics
    from reportlab.pdfbase.ttfonts import TTFont
    from reportlab.pdfgen.canvas import Canvas
    from reportlab.platypus import (
        CondPageBreak,
        Image,
        KeepTogether,
        Paragraph,
        SimpleDocTemplate,
        Spacer,
        Table,
        TableStyle,
    )

    fonts = Path(get_data_path()) / 'fonts' / 'ttf'
    if 'AvansSans' not in pdfmetrics.getRegisteredFontNames():
        pdfmetrics.registerFont(TTFont('AvansSans', str(fonts / 'DejaVuSans.ttf')))
        pdfmetrics.registerFont(TTFont('AvansSans-Bold', str(fonts / 'DejaVuSans-Bold.ttf')))
        pdfmetrics.registerFont(TTFont('AvansMono', str(fonts / 'DejaVuSansMono.ttf')))
        pdfmetrics.registerFontFamily('AvansSans', normal='AvansSans', bold='AvansSans-Bold')
    ink, secondary, rule = colors.HexColor(INK), colors.HexColor(SECONDARY), colors.HexColor(RULE)
    accent, panel = colors.HexColor(ACCENT), colors.HexColor(PANEL)

    def style(name, size=9, leading=None, font='AvansSans', color=ink, **extra):
        return ParagraphStyle(
            name, fontName=font, fontSize=size, leading=leading or size * 1.35, textColor=color, **extra
        )

    styles = dict(
        title=style('title', 20, 24, 'AvansSans-Bold'),
        subtitle=style('subtitle', 10, color=secondary),
        heading=style('heading', 11, 14, 'AvansSans-Bold', spaceBefore=6, spaceAfter=4),
        body=style('body', 8.5),
        small=style('small', 7.5, color=secondary),
        caption=style('caption', 7.5, color=secondary, spaceBefore=2),
        label=style('label', 7, color=secondary),
        value=style('value', 8.5, font='AvansSans-Bold'),
        tile_value=style('tile_value', 15, 18, 'AvansSans-Bold'),
        number=style('number', 8.5, alignment=TA_RIGHT),
        mono=style('mono', 7, font='AvansMono', color=secondary),
    )

    def text(value, name='body'):
        return Paragraph(escape(str(value)), styles[name])

    simulated = bool(result['simulated'])
    source_label = 'SIMULATION - SYNTHETIC DATA' if simulated else 'PHYSICAL ACQUISITION'
    summary, quality = result['summary'], result['quality']
    coefficients = result['coefficients']
    configuration = metadata['configuration']
    report_number = f"{result['experiment_id']} / rev. {result.get('revision', 1)}"
    width = A4[0] - 36 * mm

    story = [
        text('Aerodynamic analysis report', 'title'),
        text(f"{result['experiment_name']}  ·  {result['airfoil']}  ·  α {result['alpha_deg']:g}°", 'subtitle'),
        Spacer(1, 5 * mm),
    ]

    # Document identification: two label/value columns.
    identification = [
        ('Report number', report_number, 'Data source', source_label),
        ('Measured', _local_time(metadata['timestamp']), 'Analysed', _local_time(result['generated_at'])),
        ('Analysis status', result['status'], 'Analysis version', result['analysis_version']),
    ]
    rows = [[text(a, 'label'), text(b, 'value'), text(c, 'label'), text(d, 'value')] for a, b, c, d in identification]
    table = Table(rows, colWidths=[24 * mm, 66 * mm, 22 * mm, width - 112 * mm])
    table.setStyle(
        TableStyle(
            [
                ('VALIGN', (0, 0), (-1, -1), 'MIDDLE'),
                ('LINEBELOW', (0, 0), (-1, -1), 0.4, rule),
                ('TOPPADDING', (0, 0), (-1, -1), 3),
                ('BOTTOMPADDING', (0, 0), (-1, -1), 4),
                ('LEFTPADDING', (0, 0), (-1, -1), 0),
            ]
        )
    )
    story.append(table)
    if simulated:
        notice = Table(
            [
                [
                    Paragraph(
                        '<b>SIMULATION - SYNTHETIC DATA.</b> Pressures were generated by the simulation adapter. '
                        'Results demonstrate the measurement chain only and are not validated airfoil performance.',
                        style('notice', 8, color=colors.HexColor(CAUTION_TEXT)),
                    )
                ]
            ],
            colWidths=[width],
        )
        notice.setStyle(
            TableStyle(
                [
                    ('BACKGROUND', (0, 0), (-1, -1), colors.HexColor(CAUTION_BACKGROUND)),
                    ('BOX', (0, 0), (-1, -1), 0.6, colors.HexColor('#e6c36a')),
                    ('TOPPADDING', (0, 0), (-1, -1), 5),
                    ('BOTTOMPADDING', (0, 0), (-1, -1), 6),
                    ('LEFTPADDING', (0, 0), (-1, -1), 7),
                ]
            )
        )
        story.extend([Spacer(1, 4 * mm), notice])

    # Key results: four tiles.
    def coefficient_value(key):
        value = coefficients.get(key, {}).get('value')
        return 'n/a' if value is None else f'{value:+.4f}'

    reynolds = summary.get('actual_reynolds')
    tiles = [
        ('Lift coefficient Cl', coefficient_value('cl')),
        ('Pitching moment Cm', coefficient_value('cm')),
        ('Mean airspeed', _quantity(summary['mean_airspeed_ms'], 'm/s')),
        ('Reynolds number', 'n/a' if reynolds is None else f'{reynolds:,.0f}'),
    ]
    tile_table = Table(
        [[text(caption, 'label') for caption, _ in tiles], [text(value, 'tile_value') for _, value in tiles]],
        colWidths=[width / 4] * 4,
    )
    tile_table.setStyle(
        TableStyle(
            [
                ('BACKGROUND', (0, 0), (-1, -1), panel),
                ('LINEBEFORE', (1, 0), (-1, -1), 2, colors.white),
                ('TOPPADDING', (0, 0), (-1, 0), 7),
                ('BOTTOMPADDING', (0, -1), (-1, -1), 8),
                ('LEFTPADDING', (0, 0), (-1, -1), 8),
            ]
        )
    )
    story.extend([Spacer(1, 4 * mm), tile_table])

    # Test conditions: quantity, value with unit; two columns.
    conditions = [
        ('Airfoil', result['airfoil']),
        ('Angle of attack α', _quantity(result['alpha_deg'], '°')),
        ('Chord c', _quantity(result['chord_mm'], 'mm')),
        ('Averaging duration', _quantity(summary['duration_s'], 's')),
        ('Mean airspeed V', _quantity(summary['mean_airspeed_ms'], 'm/s')),
        ('Airspeed σ', _quantity(summary.get('airspeed_std_ms'), 'm/s', 3)),
        ('Dynamic pressure q', _quantity(summary['mean_dynamic_pressure_pa'], 'Pa')),
        ('Air density ρ', _quantity(summary['air_density_kg_m3'], 'kg/m³')),
        ('Air temperature', _quantity(summary.get('temperature_c'), '°C', 3)),
        ('Dynamic viscosity μ', _quantity(summary.get('dynamic_viscosity_pa_s'), 'Pa·s')),
        (
            'Requested Reynolds number',
            'Not set' if summary.get('requested_reynolds') is None else f"{summary['requested_reynolds']:,.0f}",
        ),
        ('Actual Reynolds number', 'Unavailable' if reynolds is None else f'{reynolds:,.0f}'),
        ('Valid samples', str(summary['valid_samples'])),
        (
            'Valid / configured taps',
            f"{quality['valid_taps']} / {quality.get('configured_taps', summary['tap_count'])}",
        ),
        ('Sensor validity', quality['sensor_validity']),
        ('Data completeness', f"{100 * quality.get('data_completeness', 0):.1f} %"),
    ]
    half = (len(conditions) + 1) // 2
    rows = []
    for index in range(half):
        left = conditions[index]
        right = conditions[index + half] if index + half < len(conditions) else ('', '')
        rows.append(
            [text(left[0], 'small'), text(left[1], 'number'), '', text(right[0], 'small'), text(right[1], 'number')]
        )
    column = (width - 6 * mm) / 2
    condition_table = Table(rows, colWidths=[column * 0.55, column * 0.45, 6 * mm, column * 0.55, column * 0.45])
    condition_table.setStyle(
        TableStyle(
            [
                ('VALIGN', (0, 0), (-1, -1), 'MIDDLE'),
                ('LINEBELOW', (0, 0), (1, -1), 0.4, rule),
                ('LINEBELOW', (3, 0), (4, -1), 0.4, rule),
                ('TOPPADDING', (0, 0), (-1, -1), 2.5),
                ('BOTTOMPADDING', (0, 0), (-1, -1), 3.5),
                ('LEFTPADDING', (0, 0), (-1, -1), 0),
                ('RIGHTPADDING', (0, 0), (-1, -1), 0),
            ]
        )
    )
    story.extend([Spacer(1, 2 * mm), text('Test conditions', 'heading'), condition_table])

    if chart and Path(chart).is_file():
        story.append(
            KeepTogether(
                [
                    text('Pressure distribution', 'heading'),
                    Image(str(chart), width=width, height=width * 4.2 / 9),
                    text(
                        'Figure 1. Pressure coefficient at the measured tap positions, suction up. '
                        'Solid: upper surface; dashed: lower surface; error bars: Cp standard deviation. '
                        'Points are connected piecewise-linearly without extrapolation.',
                        'caption',
                    ),
                ]
            )
        )

    # Integrated coefficients.
    value_label = style('value_label', 7, color=secondary, alignment=TA_RIGHT)
    rows = [
        [text('Symbol', 'label'), text('Quantity', 'label'), Paragraph('Value', value_label), text('Status', 'label')]
    ]
    for key, coefficient in coefficients.items():
        value = coefficient['value']
        rows.append(
            [
                text(key.capitalize(), 'value'),
                text(COEFFICIENT_NAMES.get(key, key)),
                text('Unavailable' if value is None else f'{value:+.4f}', 'number'),
                text(coefficient['status'], 'small'),
            ]
        )
    coefficient_table = Table(rows, colWidths=[18 * mm, width - 78 * mm, 30 * mm, 30 * mm])
    coefficient_table.setStyle(
        TableStyle(
            [
                ('VALIGN', (0, 0), (-1, -1), 'MIDDLE'),
                ('LINEBELOW', (0, 0), (-1, 0), 0.8, ink),
                ('LINEBELOW', (0, 1), (-1, -1), 0.4, rule),
                ('TOPPADDING', (0, 0), (-1, -1), 3),
                ('BOTTOMPADDING', (0, 0), (-1, -1), 4),
                ('LEFTPADDING', (0, 0), (-1, -1), 0),
                ('LEFTPADDING', (3, 0), (3, -1), 10),
            ]
        )
    )
    notes = [
        text(f"{key.capitalize()}: {coefficient['reason']}", 'small')
        for key, coefficient in coefficients.items()
        if coefficient['value'] is None or coefficient['status'] != 'FULL'
    ]
    story.extend([CondPageBreak(60 * mm), text('Aerodynamic coefficients', 'heading'), coefficient_table, *notes])

    # Method, quality and limitations.
    bullet = style('bullet', 8.5, leftIndent=9, bulletIndent=0)
    items = [result['averaging'], result['method'], result.get('coordinates', 'No valid integration interval')]
    items += quality['warnings'] + result['assumptions']
    story.append(text('Method, quality and limitations', 'heading'))
    sentences = (str(item)[:1].upper() + str(item)[1:] for item in items)
    story.extend(Paragraph(escape(sentence), bullet, bulletText='•') for sentence in sentences)

    # Configuration and traceability.
    settings = result['settings']
    trace = [
        ('Requested averaging', _quantity(configuration['averaging_s'], 's')),
        ('Sampling rate', _quantity(configuration['sample_rate_hz'], 'Hz')),
        ('Enabled pressure taps', str(summary['tap_count'])),
        *(
            (SETTING_NAMES.get(key, (key, ''))[0], _quantity(value, SETTING_NAMES.get(key, (key, ''))[1]))
            for key, value in settings.items()
        ),
        ('Geometry', metadata.get('geometry_source', 'Operator-supplied coordinates')),
        ('Description', configuration['description'] or 'None'),
        ('Analysis revision', str(result.get('revision', 1))),
    ]
    rows = [[text(name, 'small'), text(value)] for name, value in trace]
    rows.append([text('Raw data SHA-256', 'small'), text(result.get('raw_sha256', 'Unavailable'), 'mono')])
    trace_table = Table(rows, colWidths=[50 * mm, width - 50 * mm])
    trace_table.setStyle(
        TableStyle(
            [
                ('VALIGN', (0, 0), (-1, -1), 'MIDDLE'),
                ('LINEBELOW', (0, 0), (-1, -1), 0.4, rule),
                ('TOPPADDING', (0, 0), (-1, -1), 2.5),
                ('BOTTOMPADDING', (0, 0), (-1, -1), 3.5),
                ('LEFTPADDING', (0, 0), (-1, -1), 0),
            ]
        )
    )
    story.extend([CondPageBreak(50 * mm), text('Measurement configuration and traceability', 'heading'), trace_table])

    # Sign-off block for the operator and the reviewer.
    signature = Table(
        [
            [text('Operator · name and date', 'small'), '', text('Reviewed by · name and date', 'small'), ''],
        ],
        colWidths=[42 * mm, width / 2 - 48 * mm, 42 * mm, width / 2 - 36 * mm],
        rowHeights=[10 * mm],
    )
    signature.setStyle(
        TableStyle(
            [
                ('LINEBELOW', (1, 0), (1, -1), 0.4, rule),
                ('LINEBELOW', (3, 0), (3, -1), 0.4, rule),
                ('VALIGN', (0, 0), (-1, -1), 'BOTTOM'),
                ('LEFTPADDING', (0, 0), (-1, -1), 0),
            ]
        )
    )
    story.extend(
        [
            Spacer(1, 6 * mm),
            KeepTogether([signature]),
            Spacer(1, 4 * mm),
            text(
                'This report is a sectional pressure analysis. It is not a safety certificate or a validated '
                'synthetic-airfoil performance claim.',
                'small',
            ),
        ]
    )

    class NumberedCanvas(Canvas):
        """Draws header and footer after layout, so the footer can say 'Page x of y'."""

        def __init__(self, *args, **kwargs):
            super().__init__(*args, **kwargs)
            self._pages = []

        def showPage(self):
            self._pages.append(dict(self.__dict__))
            self._startPage()

        def save(self):
            for page in self._pages:
                self.__dict__.update(page)
                self._decorate(len(self._pages))
                super().showPage()
            super().save()

        def _decorate(self, total):
            left, right, top = 18 * mm, A4[0] - 18 * mm, A4[1] - 12 * mm
            self.setFillColor(accent)
            self.rect(0, A4[1] - 4 * mm, A4[0], 4 * mm, stroke=0, fill=1)
            self.setFillColor(ink)
            self.setFont('AvansSans-Bold', 9)
            self.drawString(left, top - 4 * mm, 'Avans Hogeschool')
            offset = pdfmetrics.stringWidth('Avans Hogeschool', 'AvansSans-Bold', 9) + 3 * mm
            self.setFont('AvansSans', 9)
            self.setFillColor(secondary)
            self.drawString(left + offset, top - 4 * mm, 'Aerospace Engineering  ·  Wind tunnel 2026')
            self.drawRightString(right, top - 4 * mm, 'Aerodynamic analysis report')
            self.setStrokeColor(rule)
            self.setLineWidth(0.5)
            self.line(left, top - 7 * mm, right, top - 7 * mm)
            self.line(left, 16 * mm, right, 16 * mm)
            self.setFont('AvansSans', 7.5)
            self.drawString(left, 11 * mm, 'Report ' + report_number)
            page = f'Page {self._pageNumber} of {total}'
            self.drawRightString(right, 11 * mm, page)
            self.setFillColor(colors.HexColor(CAUTION_TEXT) if simulated else secondary)
            self.setFont('AvansSans-Bold', 7.5)
            self.drawRightString(right - pdfmetrics.stringWidth(page, 'AvansSans', 7.5) - 5 * mm, 11 * mm, source_label)

    SimpleDocTemplate(
        str(destination),
        pagesize=A4,
        leftMargin=18 * mm - 6,  # Frames add 6 pt padding; content then aligns with the header rule.
        rightMargin=18 * mm - 6,
        topMargin=26 * mm,
        bottomMargin=22 * mm,
        title=f"Aerodynamic analysis report - {result['experiment_name']}",
        author='Avans Windtunnel 2026 HMI',
        subject=source_label,
    ).build(story, canvasmaker=NumberedCanvas)


def write_exports(folder, result, metadata):
    folder.mkdir(parents=True, exist_ok=True)
    save_json(folder / 'analysis.json', result)
    if result['cp']:
        _csv(folder / 'processed_data.csv', list(result['cp'][0]), result['cp'])
    valid = [point for point in result['cp'] if point['cp'] is not None]
    if valid:
        fields = [
            'tap_id',
            'source',
            'surface',
            'x_c',
            'z_c',
            'mean_pressure_pa',
            'reference_pressure_pa',
            'dynamic_pressure_pa',
            'cp',
            'pressure_std_pa',
            'cp_std',
            'valid_sample_count',
        ]
        _csv(folder / 'cp_curve.csv', fields, valid)
        plot_cp([result], folder / 'cp_distribution.png')
        plot_cp([result], folder / 'cp_distribution.svg', format='svg')
    if any(value['value'] is not None for value in result['coefficients'].values()):
        row = dict(
            experiment_id=result['experiment_id'],
            airfoil=result['airfoil'],
            alpha_deg=result['alpha_deg'],
            mean_airspeed_ms=result['summary']['mean_airspeed_ms'],
            calculation_status=result['status'],
            analysis_version=result['analysis_version'],
            source=result['source'],
        )
        row.update(
            {
                key: result['summary'].get(key)
                for key in (
                    'requested_reynolds',
                    'actual_reynolds',
                    'temperature_c',
                    'dynamic_viscosity_pa_s',
                    'applied_airspeed_setpoint_ms',
                )
            }
        )
        row.update(
            chord_mm=result['chord_mm'],
            air_density_kg_m3=result['summary']['air_density_kg_m3'],
            measured_airspeed_ms=result['summary']['mean_airspeed_ms'],
        )
        row.update({key: value['value'] for key, value in result['coefficients'].items()})
        row.update({key + '_status': value['status'] for key, value in result['coefficients'].items()})
        _csv(folder / 'coefficients.csv', list(row), [row])
    report_chart = folder / 'report_chart.png'
    if valid:
        plot_cp([result], report_chart, title=False)  # The report carries its own figure caption.
    report_pdf(result, metadata, folder / 'analysis_report.pdf', report_chart)
    report_chart.unlink(missing_ok=True)
