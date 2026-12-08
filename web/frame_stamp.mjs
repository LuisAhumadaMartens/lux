export const frameStampGrid = 8;
export const frameStampMinimumSize = 64;
export const frameStampMinimumContrast = 48;
export const frameStampMarker = 0x80000000;
export const frameStampMaxStream = 63;
export const frameStampMaxFrame = 0xffffff;

const cells = frameStampGrid * frameStampGrid;
const pairs = cells / 2;
const lattice = 4;
const latticeDenominator = 16;
const latticeFirst = 5;
const divisions = frameStampGrid * 2;

function cellBounds(index, width, height) {
  const column = index % frameStampGrid;
  const row = Math.floor(index / frameStampGrid);
  const left = Math.floor((column * width) / divisions);
  const top = Math.floor((row * height) / divisions);
  return {
    left,
    top,
    width: Math.floor(((column + 1) * width) / divisions) - left,
    height: Math.floor(((row + 1) * height) / divisions) - top,
  };
}

function latticeOffset(extent, step) {
  return Math.floor((extent * (latticeFirst + 2 * step)) / latticeDenominator);
}

function cellLevel(sample, index, width, height) {
  const cell = cellBounds(index, width, height);
  let sum = 0;
  for (let row = 0; row < lattice; row += 1) {
    const y = cell.top + latticeOffset(cell.height, row);
    for (let column = 0; column < lattice; column += 1) {
      sum += sample(cell.left + latticeOffset(cell.width, column), y);
    }
  }
  return Math.floor(sum / (lattice * lattice));
}

function readGrid(sample, width, height) {
  let word = 0;
  for (let pair = 0; pair < pairs; pair += 1) {
    const direct = cellLevel(sample, pair, width, height);
    const complement = cellLevel(sample, pair + pairs, width, height);
    if (Math.abs(direct - complement) < frameStampMinimumContrast) {
      return null;
    }
    word = ((word << 1) | (direct > complement ? 1 : 0)) >>> 0;
  }
  return word >>> 30 === 2 ? word : null;
}

function validGeometry(width, height, stride, bytesPerSample, available) {
  if (
    !Number.isInteger(width) ||
    !Number.isInteger(height) ||
    !Number.isInteger(stride) ||
    width < frameStampMinimumSize ||
    height < frameStampMinimumSize ||
    (bytesPerSample !== 1 && bytesPerSample !== 2)
  ) {
    return false;
  }
  const rowBytes = width * bytesPerSample;
  if (stride < rowBytes) {
    return false;
  }
  return stride * (Math.floor(height / 2) - 1) + rowBytes <= available;
}

export function readFrameStamp(luma) {
  const bytesPerSample = luma.bytesPerSample ?? 1;
  const shift = luma.shift ?? 0;
  const stride = luma.stride ?? luma.width * bytesPerSample;
  if (
    !validGeometry(luma.width, luma.height, stride, bytesPerSample, luma.bytes.length) ||
    shift < 0 ||
    shift > 8
  ) {
    return null;
  }
  const { bytes } = luma;
  const sample =
    bytesPerSample === 1
      ? (x, y) => bytes[y * stride + x]
      : (x, y) => {
          const offset = y * stride + x * 2;
          return ((bytes[offset] | (bytes[offset + 1] << 8)) >> shift) & 0xff;
        };
  return readGrid(sample, luma.width, luma.height);
}

export function readQuarterStamp(quarter) {
  const { bytes, size } = quarter;
  if (!Number.isInteger(size) || size < 1 || bytes.length < size * size) {
    return null;
  }
  return readGrid((x, y) => bytes[y * size + x], size * 2, size * 2);
}

export function unpackFrameStamp(word) {
  if (!Number.isInteger(word) || word < 0 || word > 0xffffffff || word >>> 30 !== 2) {
    return null;
  }
  return { stream: (word >>> 24) & frameStampMaxStream, frame: word & frameStampMaxFrame };
}
