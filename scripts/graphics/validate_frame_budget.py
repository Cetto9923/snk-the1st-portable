#!/usr/bin/env python3
"""Validate frame-budget rows against the matching game-frame trace."""
import argparse
import csv
import json
from pathlib import Path


def validate(budget_path, frames_path):
    with budget_path.open(newline='') as source:
        rows = list(csv.DictReader(source))
    with frames_path.open(newline='') as source:
        reader = csv.DictReader(source)
        if 'present_result' not in (reader.fieldnames or ()):
            raise ValueError('game-frame trace has no presentation outcome')
        frames = {}
        for row in reader:
            frame = int(row['frame'])
            if frame in frames:
                raise ValueError(f'duplicate game frame {frame}')
            frames[frame] = row
    grouped = {kind: [] for kind in ('F', 'P', 'S', 'R')}
    for row in rows:
        kind = row.pop('kind')
        if kind not in grouped:
            raise ValueError(f'unknown row kind {kind}')
        grouped[kind].append({key: int(value) for key, value in row.items()})
    if any(not group for group in grouped.values()):
        raise ValueError('missing frame, packet, submission or retirement rows')
    boundaries = {row['frame']: row['a'] for row in grouped['F']}
    if len(boundaries) != len(grouped['F']):
        raise ValueError('duplicate frame boundary')
    first, last = min(boundaries), max(boundaries)
    if set(boundaries) != set(range(first, last + 1)):
        raise ValueError('missing frame boundary')
    for frame, timestamp in boundaries.items():
        if frame not in frames or frame - 1 not in frames:
            raise ValueError(f'missing game-frame trace for {frame}')
        presented = int(frames[frame]['monotonic_ns'])
        if int(frames[frame]['present_result']) != 0:
            raise ValueError(f'frame {frame} was not queued successfully')
        if not presented <= timestamp < presented + 1_000_000:
            raise ValueError(f'frame {frame} clocks do not align')
    submissions = {row['id']: row for row in grouped['S']}
    retirements = {row['id']: row for row in grouped['R']}
    if (len(submissions) != len(grouped['S']) or
            len(retirements) != len(grouped['R']) or
            submissions.keys() != retirements.keys()):
        raise ValueError('missing or duplicate slot submission/retirement')
    if any(row['frame'] not in boundaries for group in grouped.values() for row in group):
        raise ValueError('budget row outside captured frames')
    for slot, submission in submissions.items():
        retirement = retirements[slot]
        if (submission['frame'] != retirement['frame'] or
                not submission['b'] <= submission['c'] <= retirement['a'] <= retirement['b'] <= retirement['c']):
            raise ValueError(f'slot {slot} timing or frame mismatch')
        if retirement['p1'] == 2**64 - 1:
            raise ValueError(f'slot {slot} lacks a GPU timestamp')
    for frame in boundaries:
        packets = [row for row in grouped['P'] if row['frame'] == frame]
        if not packets or not any(row['frame'] == frame for row in grouped['S']):
            raise ValueError(f'frame {frame} lacks packet or slot rows')
        start, end = int(frames[frame - 1]['monotonic_ns']), int(frames[frame]['monotonic_ns'])
        if any(not start <= row['a'] <= row['b'] <= end for row in packets):
            raise ValueError(f'frame {frame} packet outside game frame')
        for field, column in (('draws', 'p3'), ('dispatches', 'p4')):
            if sum(row[column] for row in packets) != int(frames[frame][field]) - int(frames[frame - 1][field]):
                raise ValueError(f'frame {frame} {field} count mismatch')
    return {'first': first, 'last': last, 'rows': len(rows), 'slots': len(submissions)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('budget', type=Path)
    parser.add_argument('frames', type=Path)
    args = parser.parse_args()
    print(json.dumps(validate(args.budget, args.frames), indent=2))


if __name__ == '__main__':
    main()
