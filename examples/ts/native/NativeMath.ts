import type { Int32, NativeModule } from "cfabric:native";
import { NativeModuleRegistry } from "cfabric:native";

export interface Spec extends NativeModule {
    scale(value: number, twice: boolean): number;
    accepts(value: number): boolean;
    increment(value: Int32): Int32;
}

export default NativeModuleRegistry.getEnforcing<Spec>("native_math_");
