export declare function formatMessage(pattern: string, args?: Readonly<Record<string, string | number>>, locale?: string): string;
export declare function resolveUiLocale(requested?: string | null): "en" | "ru" | "en-XA" | "ar-XB";
export declare function uiDirection(locale?: string | null): "ltr" | "rtl";
export declare function uiString(key: string, args?: Readonly<Record<string, string | number>>, locale?: string): string;
export declare function formatClock(seconds: number): string;
